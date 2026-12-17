#include "Diagnostics/CullingDetailJson.h"
#include "Diagnostics/GrassUploadDetailJson.h"
#include "Menu/SettingsPage.h"
#include "Profiler.h"
#include "Utils/FeatureProfiling.h"
#include "Utils/GraphSampleGate.h"
#include "Utils/LegitProfiler.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <imgui_internal.h>
#include <iostream>
#include <limits>
#include <map>
#include <optional>
#include <stdexcept>
#include <unordered_map>

#define private public
#include "Menu/ProfilingRenderer.h"
#undef private

namespace SKSE::stl
{
	template <class F>
	struct scope_exit
	{
		F function;
		explicit scope_exit(F f) : function(std::move(f)) {}
		~scope_exit() { function(); }
	};
}
namespace Util
{
	struct DisableGuard
	{
		explicit DisableGuard(bool disabled) { ImGui::BeginDisabled(disabled); }
		~DisableGuard() { ImGui::EndDisabled(); }
	};
	namespace Color
	{
		ImVec4 SecondaryText() { return ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled); }
		ImVec4 PerformanceDelta(int direction) { return direction == 0 ? ImGui::GetStyleColorVec4(ImGuiCol_Text) : direction < 0 ? ImVec4(0, 1, 0, 1) :
			                                                                                                                       ImVec4(1, 0, 1, 1); }
	}
	float GetUIScale() { return 1.0f; }
	bool HoverTooltipWrapper() { return false; }
	void AddTooltip(const char*, ImGuiHoveredFlags = 0) {}
	namespace Widgets
	{
		bool Checkbox(const char* label, bool* value) { return ImGui::Checkbox(label, value); }
	}
}
namespace MenuUI
{
	int chosenMode = 1;
	int choiceDraws = 0;
	int ChoiceCards(const char*, int, std::span<const Choice>, int*, bool, int*)
	{
		++choiceDraws;
		return chosenMode;
	}
	std::string offeredHelp;
	void SectionHeading(const char* text, const char* help)
	{
		ImGui::TextUnformatted(text);
		if (help)
			offeredHelp += help;
	}
	bool AvailabilityNotice(const char* text, const char*)
	{
		ImGui::TextWrapped("%s", text);
		return false;
	}
	void PageNotice(std::string_view text, NoticeKind, std::string_view) { ImGui::TextWrapped("%.*s", static_cast<int>(text.size()), text.data()); }
	void DetailText(const char* text) { ImGui::TextWrapped("%s", text); }
	bool DetailNote(const char* text, const char*)
	{
		DetailText(text);
		return false;
	}
}
struct Feature
{
	std::string name;
	bool enabled = true, loaded = true, supported = true, hidden = false;
	static inline std::vector<Feature*> registry;
	static const auto& GetFeatureList() { return registry; }
	bool IsInMenu() const { return true; }
	bool IsHiddenFromUserView() const { return hidden; }
	std::string GetShortName() const { return name; }
	std::string GetDisplayName() const { return name; }
	bool IsPerformanceToggleEnabled() const { return enabled; }
	bool measurable = false;
	bool SupportsPerformanceCostMeasurement() const { return measurable; }
};
struct PerformanceTuningRenderer
{
	static void RenderFeaturePerformanceCounters(Feature*);
	static bool HasActiveMeasurements() { return false; }
	static bool BlocksSettingsInteraction() { return HasActiveMeasurements(); }
	static const char* GetFeatureToggleFailureReason(Feature*) { return nullptr; }
	static inline std::map<std::string, ImRect> switches;
	static inline std::map<std::string, ImGuiID> ids;
	static void RenderFeatureEnabledControl(Feature* feature, const char*)
	{
		const Util::DisableGuard disabled(!feature->loaded || !feature->supported);
		ImGui::Checkbox("Enabled", &feature->enabled);
		switches[feature->name] = { ImGui::GetItemRectMin(), ImGui::GetItemRectMax() };
		ids[feature->name] = ImGui::GetItemID();
	}
};
namespace globals
{
	struct MenuState
	{
		bool IsEnabled = true;
	} menuState;
	auto* menu = &menuState;
	struct RenderState
	{
		uint32_t frameCount = 0;
	} renderState;
	auto* state = &renderState;

	struct TimingSource
	{
		bool enabled = true;
		bool initialized = true;
		int requests = 0, enableWrites = 0;
		int clears = 0;
		bool capturing = false;
		void ClearTimers()
		{
			++clears;
			results.clear();
			immediateCpu.reset();
		}
		Profiler::CaptureSessionProgress GetBoundedCaptureProgress() const
		{
			Profiler::CaptureSessionProgress progress;
			if (capturing)
				progress.state = Profiler::CaptureSessionState::Running;
			return progress;
		}
		std::vector<Profiler::TimerResult> results;
		std::optional<std::vector<Profiler::TimerResult>> immediateCpu;
		bool IsUserEnabled() const { return enabled; }
		bool IsInitialized() const { return initialized; }
		void SetUserEnabled(bool value)
		{
			enabled = value;
			++enableWrites;
		}
		Profiler::CaptureMode requestedMode = Profiler::CaptureMode::None;
		std::vector<Profiler::ExternalGpuTiming> externalGpuTimings;
		void RequestCapture(Profiler::CaptureMode mode = Profiler::CaptureMode::Both)
		{
			++requests;
			requestedMode = mode;
		}
		auto GetExternalGpuTimings() const { return externalGpuTimings; }
		const auto& GetResults(bool = true) const { return results; }
		uint64_t GetCpuPublicationCount() const { return immediateCpu ? 1 : 0; }
		const auto& GetImmediateCpuResults(bool = true) const { return *immediateCpu; }
		uint64_t retirements = 0;
		uint64_t GetHistoryEpoch() const { return clears + retirements; }
		uint64_t GetHistoryResetEpoch() const { return clears; }
		bool gpuCaptureActive = true;
		uint64_t GetGpuCaptureEpoch() const { return enabled && gpuCaptureActive ? static_cast<uint64_t>(clears) : 0; }
	} source;
	auto* profiler = &source;
	namespace features
	{
		struct Overlay
		{
			void DrawRenderTargetProfiling() { ImGui::TextUnformatted("Render Targets"); }
		} performanceOverlay;
	}
}

static int frameReads = 0, topCounterDraws = 0, g_featureTimingFeedback = 0;
static bool requestedFrameSamples = false;
static std::array<int, 4> FeatureCounterDirections(Feature*, const ProfilingRenderer::PerformanceTimingSummary&) { return {}; }
static void RenderTopPerformanceCounters(const ProfilingRenderer::PerformanceTimingSummary&, bool, std::array<int, 4>) { ++topCounterDraws; }

// The extracted helpers also serve global graphs outside this feature-view test.
ProfilingRenderer::PerformanceTimingSummary ProfilingRenderer::CaptureFrameTimingSummary(bool requestCapture, bool includeSamples)
{
	++frameReads;
	requestedFrameSamples = includeSamples;
	if (requestCapture && globals::profiler)
		globals::profiler->RequestCapture();
	return {};
}

#pragma warning(push)
#pragma warning(disable: 4505)
#include "feature_profiling_under_test.h"
#pragma warning(pop)

namespace
{
	void Check(bool value, const char* message)
	{
		if (!value)
			throw std::runtime_error(message);
	}

	void AddTimer(const std::string& name, float gpu, float cpu, float gpuOutermost = -1, float cpuOutermost = -1)
	{
		static std::map<std::string, std::array<float, Profiler::kHistorySize>> histories;
		auto& gpuHistory = histories[name + "gpu"];
		auto& cpuHistory = histories[name + "cpu"];
		gpuHistory.fill(gpu);
		cpuHistory.fill(cpu);
		auto& gpuInclusive = histories[name + "gpuOutermost"];
		auto& cpuInclusive = histories[name + "cpuOutermost"];
		gpuInclusive.fill(gpuOutermost < 0 ? gpu : gpuOutermost);
		cpuInclusive.fill(cpuOutermost < 0 ? cpu : cpuOutermost);
		Profiler::TimerResult timer;
		timer.name = name;
		timer.valid = true;
		timer.activeGpu = timer.hasGpu = gpu >= 0;
		timer.activeCpu = timer.hasCpu = cpu >= 0;
		timer.historyBuffer = gpuHistory.data();
		timer.cpuHistoryBuffer = cpuHistory.data();
		timer.outermostGpuHistoryBuffer = gpuInclusive.data();
		timer.outermostCpuHistoryBuffer = cpuInclusive.data();
		timer.historyHead = timer.cpuHistoryHead = 60;
		timer.historyCount = timer.activeGpu ? 60 : 0;
		timer.cpuHistoryCount = timer.activeCpu ? 60 : 0;
		globals::source.results.push_back(timer);
	}

	std::string Draw(const char* feature, int mode, float panelWidth = 1500, float fontSize = 13, bool selectMode = true)
	{
		MenuUI::offeredHelp.clear();
		MenuUI::chosenMode = selectMode ? mode : -1;
		++globals::renderState.frameCount;
		ImGui::NewFrame();
		ImGui::SetNextWindowPos({ 0, 0 });
		ImGui::SetNextWindowSize({ panelWidth, 1000 });
		ImGui::Begin("Profiling test", nullptr, ImGuiWindowFlags_NoSavedSettings);
		ImGui::PushFont(ImGui::GetFont(), fontSize);
		ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, { fontSize * .75f, fontSize * .5f });
		ImGui::LogToBuffer();
		if (mode < 0)
			ProfilingRenderer::RenderFeaturePerformanceSummary(feature);
		else
			ProfilingRenderer::RenderFeatureTimers(feature);
		const std::string text = GImGui->LogBuffer.c_str();
		ImGui::LogFinish();
		if (panelWidth < 1500) {
			for (int i = 0; i < GImGui->Tables.GetBufSize(); ++i) {
				const auto* table = GImGui->Tables.GetByIndex(i);
				if (!table || table->LastFrameActive != ImGui::GetFrameCount())
					continue;
				for (int column = 1; column < table->ColumnsCount; ++column)
					Check(table->Columns[column].WidthGiven >= ImGui::CalcTextSize("20.000").x,
						"shared timing metrics clip at the measurement panel's body size");
			}
		}
		ImGui::PopStyleVar();
		ImGui::PopFont();
		ImGui::End();
		ImGui::Render();
		return text;
	}
}

static void TestMetricCounterLayout()
{
	for (const float fontSize : { 13.0f, 27.0f, 39.0f }) {
		for (const float cardWidth : { fontSize * 10, fontSize * 16 }) {
			ImGui::NewFrame();
			ImGui::SetNextWindowPos({ 0, 0 });
			ImGui::SetNextWindowSize({ cardWidth + 16, 900 });
			ImGui::Begin("Counters", nullptr, ImGuiWindowFlags_NoDecoration);
			ImGui::PushFont(ImGui::GetFont(), fontSize);
			const auto colorDepth = GImGui->ColorStack.Size;
			const auto styleDepth = GImGui->StyleVarStack.Size;
			const auto fontDepth = GImGui->FontStack.Size;
			for (const auto* label : { "Frame", "VR GPU total", "VR CPU", "FPS" }) {
				const int direction = label[0] == 'F' ? -1 : 1;
				RenderMetricCounter(label, 99.99f, "%.2f ms", true, 1000.0f, direction);
				const auto* child = GImGui->CurrentWindow->DC.ChildWindows.back();
				const auto valueColor = ImGui::GetColorU32(Util::Color::PerformanceDelta(direction));
				Check(std::ranges::any_of(child->DrawList->VtxBuffer, [valueColor](const auto& vertex) { return vertex.col == valueColor; }),
					"changed values must render with the shared performance colour");
				Check(child->DC.CursorMaxPos.x <= child->InnerRect.Max.x && child->DC.CursorMaxPos.y <= child->InnerRect.Max.y,
					"timing cards clip their contents");
			}
			Check(GImGui->ColorStack.Size == colorDepth && GImGui->StyleVarStack.Size == styleDepth && GImGui->FontStack.Size == fontDepth,
				"timing cards leak UI style");
			ImGui::PopFont();
			ImGui::End();
			ImGui::Render();
		}
		for (const float width : { 180.0f, 450.0f, 1200.0f }) {
			for (const int direction : { -1, 0, 1 }) {
				ImGui::NewFrame();
				ImGui::SetNextWindowPos({ 0, 0 });
				ImGui::SetNextWindowSize({ width + 16, 900 });
				ImGui::Begin("Inline timings", nullptr, ImGuiWindowFlags_NoDecoration);
				ImGui::PushFont(ImGui::GetFont(), fontSize);
				const auto origin = ImGui::GetCursorScreenPos();
				const auto layout = LayoutInlineTimings(width);
				const auto children = GImGui->CurrentWindow->DC.ChildWindows.Size;
				const auto fontDepth = GImGui->FontStack.Size;
				std::array<float, 4> numberTop{};
				for (std::size_t index = 0; index < 4; ++index) {
					const auto column = index % layout.columns;
					const auto rowStart = index - column;
					Check(layout.positions[index].x == layout.positions[column].x && layout.positions[index].y == layout.positions[rowStart].y,
						"wrapped metrics must share horizontal and vertical alignment");
					ImRect previous;
					for (const float value : { 9.9f, 99.99f, 1000.0f }) {
						ImGui::SetCursorScreenPos({ origin.x + layout.positions[index].x, origin.y + layout.positions[index].y });
						const auto firstVertex = ImGui::GetWindowDrawList()->VtxBuffer.Size;
						RenderInlineTiming(index, value, true, direction, layout);
						const auto bounds = GImGui->LastItemData.Rect;
						Check(bounds.Min.x >= origin.x && bounds.Max.x <= origin.x + width && bounds.Max.y <= origin.y + layout.size.y,
							"inline metrics wrap without shrinking or clipping");
						if (value != 9.9f)
							Check(bounds.Min.x == previous.Min.x && bounds.Max.x == previous.Max.x && bounds.Min.y == previous.Min.y && bounds.Max.y == previous.Max.y,
								"changing values must not move the inline groups or units");
						previous = bounds;
						char number[32];
						std::snprintf(number, sizeof(number), "%.1f", value);
						const auto color = ImGui::GetColorU32(Util::Color::PerformanceDelta(direction));
						int coloredVertices = 0;
						float top = FLT_MAX;
						const auto& vertices = ImGui::GetWindowDrawList()->VtxBuffer;
						for (int i = firstVertex; i < vertices.Size; ++i) {
							if (vertices[i].col == color) {
								++coloredVertices;
								top = std::min(top, vertices[i].pos.y);
							}
						}
						if (value == 9.9f)
							numberTop[index] = top;
						Check(coloredVertices == std::strlen(number) * 4,
							"only numbers receive the significance colour; labels and units stay neutral");
					}
					Check(numberTop[index] == numberTop[rowStart], "numbers in each row must share a baseline");
				}
				for (const auto& [value, expected] : std::array{
						 std::pair{ 9999.99f, "1e+04" }, std::pair{ 10000000.0f, "1e+07" },
						 std::pair{ std::numeric_limits<float>::infinity(), "--" },
						 std::pair{ std::numeric_limits<float>::quiet_NaN(), "--" }, std::pair{ -1.0f, "--" } }) {
					ImGui::SetCursorScreenPos({ origin.x, origin.y + layout.size.y + 20 });
					ImGui::LogToBuffer();
					RenderInlineTiming(0, value, true, direction, layout);
					const std::string text = GImGui->LogBuffer.c_str();
					ImGui::LogFinish();
					Check(text.find(expected) != std::string::npos && GImGui->LastItemData.Rect.Max.x <= origin.x + layout.sizes[0].x,
						"extreme FPS and invalid samples must retain bounded, honest readouts");
				}
				Check(GImGui->CurrentWindow->DC.ChildWindows.Size == children && GImGui->FontStack.Size == fontDepth && ImGui::GetFontSize() == fontSize,
					"inline timings use the current body font and create no counter boxes");
				ImGui::PopFont();
				ImGui::End();
				ImGui::Render();
			}
		}
	}
}

static void TestFeatureSwitches()
{
	Feature active{ "DynamicCubemaps" }, inactive{ "ImageBasedLighting", false }, unloaded{ "ScreenSpaceGI", false, false }, hidden{ "Wetterness", true, true, true, true }, excluded{ "Screenshot" };
	Feature::registry = { &inactive, &excluded, &active, &hidden, &unloaded };
	auto draw = [] {
		ImGui::NewFrame();
		ImGui::SetNextWindowPos({ 0, 0 });
		ImGui::SetNextWindowSize({ 800, 1000 });
		ImGui::Begin("Feature switches", nullptr, ImGuiWindowFlags_NoSavedSettings);
		Check(ProfilingRenderer::RenderFeatureSwitches(), "registered features missing without timing samples");
		ImGui::End();
		ImGui::Render();
	};
	for (int i = 0; i < 3; ++i) draw();
	Check(PerformanceTuningRenderer::switches.size() == 3, "feature list must include inactive and unloaded entries but exclude hidden/non-profiled features");
	Check(PerformanceTuningRenderer::ids.at(active.name) != PerformanceTuningRenderer::ids.at(inactive.name), "feature switches share an ImGui ID");
	auto click = [&](const std::string& name) {
		const auto position = PerformanceTuningRenderer::switches.at(name).GetCenter();
		auto& io = ImGui::GetIO();
		io.AddMousePosEvent(position.x, position.y);
		draw();
		io.AddMouseButtonEvent(0, true);
		draw();
		io.AddMouseButtonEvent(0, false);
		draw();
	};
	const auto clears = globals::source.clears;
	globals::source.enabled = false;
	click(inactive.name);
	Check(inactive.enabled && globals::source.clears == clears + 1 && !globals::source.enabled, "switch applies runtime state and clears old timings without enabling profiling");
	globals::source.capturing = true;
	click(active.name);
	Check(active.enabled && globals::source.clears == clears + 1, "bounded capture allows a settings mutation");
	globals::source.capturing = false;
	click(unloaded.name);
	Check(!unloaded.enabled && globals::source.clears == clears + 1, "unloaded feature is toggleable");
	click(active.name);
	Check(!active.enabled && globals::source.clears == clears + 2, "active feature cannot be switched off");
	globals::source.enabled = true;
	Feature::registry.clear();
}

static void TestAggregateHistory()
{
	auto draw = [] {
		++globals::renderState.frameCount;
		ImGui::NewFrame();
		ImGui::SetNextWindowPos({ 0, 0 });
		ImGui::SetNextWindowSize({ 1000, 1000 });
		ImGui::Begin("Aggregate", nullptr, ImGuiWindowFlags_NoSavedSettings);
		ImGui::LogToBuffer();
		ProfilingRenderer::RenderStatistics(true, true, false);
		const std::string text = GImGui->LogBuffer.c_str();
		ImGui::LogFinish();
		ImGui::End();
		ImGui::Render();
		return text;
	};
	globals::source.ClearTimers();
	AddTimer("DynamicCubemaps::Pass", 2, .2f);
	AddTimer("ImageBasedLighting::Pass", 3, .3f);
	MenuUI::chosenMode = 0;
	for (uint32_t i = 0; i < Util::GraphSampleGate::kWarmupFrames + 3; ++i) draw();
	Check(std::abs(ProfilingRenderer::cachedTotalAvgMs - 5) < .0001f, "aggregate does not include all active instrumented scopes");
	Check(ProfilingRenderer::gpuGraph.GetPeakFrameTime() > .0049f, "aggregate graph misses live samples");
	++globals::source.retirements;
	draw();
	Check(ProfilingRenderer::gpuGraph.GetPeakFrameTime() > .0049f, "retiring an idle timer erased aggregate history");
	globals::source.results.front().activeGpu = false;
	draw();
	Check(std::abs(ProfilingRenderer::gpuGraph.GetTotalTaskTime(0) * 1000 - ProfilingRenderer::cachedTotalAvgMs) < .0001f,
		"aggregate graph disagrees with its table when a pass skips a frame");
	ProfilingRenderer::timeSinceLastUpdate = kStatsRefreshSeconds;
	draw();
	Check(std::abs(ProfilingRenderer::cachedTotalAvgMs - 5) < .0001f,
		"aggregate refresh drops an inactive pass with valid rolling history");
	globals::source.ClearTimers();
	AddTimer("DynamicCubemaps::Pass", 2, .2f);
	const auto text = draw();
	Check(std::abs(ProfilingRenderer::cachedTotalAvgMs - 2) < .0001f && ProfilingRenderer::gpuGraph.GetPeakFrameTime() == 0, "aggregate or graph retains disabled-feature history");
	for (uint32_t i = 0; i < Util::GraphSampleGate::kWarmupFrames + 3; ++i) draw();
	Check(std::abs(ProfilingRenderer::gpuGraph.GetPeakFrameTime() - .002f) < .00001f, "graph fails to refill after its established warmup");
	Check(text.contains("Instrumented GPU total") && text.contains("Features (in-game switches)"), "aggregate page is missing live totals or feature list");
	Check(text.find("Render Targets") < text.find("Instrumented GPU total") && text.find("Features (in-game switches)") > text.find("Instrumented GPU total"), "profiling sections are out of order");
	MenuUI::chosenMode = 1;
	draw();
	Check(std::abs(ProfilingRenderer::cachedTotalAvgMs - .2f) < .0001f, "CPU selection retains GPU totals");
	for (uint32_t i = 0; i < Util::GraphSampleGate::kWarmupFrames + 2; ++i) draw();
	globals::source.results.front().activeCpu = false;
	draw();
	Check(std::abs(ProfilingRenderer::gpuGraph.GetTotalTaskTime(0) * 1000 - ProfilingRenderer::cachedTotalAvgMs) < .0001f,
		"CPU graph disagrees with its table when a pass skips a frame");
	globals::source.ClearTimers();
	AddTimer("SnowCover::ScanFireSources", -1, 1);
	globals::source.immediateCpu = std::move(globals::source.results);
	globals::source.results.clear();
	AddTimer("DynamicCubemaps::Pass", 2, .2f);
	draw();
	Check(std::abs(ProfilingRenderer::cachedTotalAvgMs - 1) < .0001f &&
			  ProfilingRenderer::cachedGroups.size() == 1 && ProfilingRenderer::cachedGroups.front().name == "SnowCover",
		"aggregate CPU view waited for GPU results or included stale CPU histories");
	globals::source.ClearTimers();
}

static void TestFeatureHeaderCounters()
{
	const auto requests = globals::source.requests;
	const auto checkPage = [](Feature& feature, bool visible) {
		ImGui::NewFrame();
		ImGui::SetNextWindowPos({ 0, 0 });
		ImGui::SetNextWindowSize({ 1000, 900 });
		ImGui::Begin("Feature counters", nullptr, ImGuiWindowFlags_NoDecoration);
		const auto reads = frameReads;
		const auto draws = topCounterDraws;
		PerformanceTuningRenderer::RenderFeaturePerformanceCounters(&feature);
		Check(frameReads == reads + int(visible) && topCounterDraws == draws + int(visible),
			"Header counters skipped an eligible feature or read timings on an inactive page");
		if (visible)
			Check(!requestedFrameSamples, "Header counters unnecessarily copied frame histories");
		ImGui::End();
		ImGui::Render();
	};
	Feature cubemaps{ "DynamicCubemaps" }, skin{ "Skin" }, excluded{ "Screenshot" };
	checkPage(cubemaps, true);
	checkPage(skin, true);
	checkPage(excluded, false);
	cubemaps.loaded = false;
	checkPage(cubemaps, false);
	globals::menuState.IsEnabled = false;
	checkPage(skin, false);
	globals::menuState.IsEnabled = true;
	Check(globals::source.requests == requests, "Live header counters requested profiling");
}

static void TestImmediateCpuAndReset()
{
	globals::source.ClearTimers();
	globals::source.gpuCaptureActive = false;
	AddTimer("SnowCover::BindTextures", -1, 5);
	for (uint32_t frame = 0; frame < Util::GraphSampleGate::kWarmupFrames + 2; ++frame)
		Draw("SnowCover", 2);
	auto& graph = ProfilingRenderer::featureGraphs.at("SnowCover").cpuGraph;
	Check(graph.GetPeakFrameTime() > 0, "CPU-only graph did not acquire samples");
	++globals::source.retirements;
	Draw("SnowCover", 2);
	Check(graph.GetPeakFrameTime() > 0, "Retiring an unrelated timer erased the graph");
	globals::source.ClearTimers();
	AddTimer("SnowCover::ScanFireSources", -1, 1);
	globals::source.immediateCpu = std::move(globals::source.results);
	globals::source.results.clear();
	AddTimer("SnowCover::BindTextures", -1, 5);
	Draw("SnowCover", 2);
	Check(std::abs(ProfilingRenderer::featureStatistics["SnowCover"][1].data.totalAvg - 1) < .00001f && graph.GetPeakFrameTime() == 0,
		"CPU reset or immediate publication retained stale GPU-delayed CPU samples");
	Check(ProfilingRenderer::HasFeatureTimers("SnowCover"), "CPU publication alone did not expose the feature");
	const auto summary = ProfilingRenderer::CapturePerformanceTimingSummary({ "SnowCover" }, false);
	Check(summary.features.at("SnowCover").hasCpu && !summary.features.at("SnowCover").hasGpu &&
			  std::abs(summary.cpuTotalMs - 1) < .00001f,
		"Tuning summary ignored immediate CPU publications");
	globals::source.gpuCaptureActive = true;
	globals::source.ClearTimers();
}

static void TestSummaryOwnership()
{
	globals::source.ClearTimers();
	AddTimer("IBL::EnvDiffuseIBL", 2, .2f);
	AddTimer("UnderwaterDepthOfField::InputFog", 3, .3f);
	AddTimer("Upscaling::DLSS", 4, .4f, 9, .9f);
	AddTimer("Upscaling::DLSSNeuralRenderingStereo", 5, .5f, 0, 0);
	AddTimer("FoveatedRender::EncodeUpscalingTextures", 6, .6f);
	AddTimer("SSS::RayMarch", 7, .7f);
	AddTimer("SharedScene::World", 20, 2);
	const auto requests = globals::source.requests;
	const auto summary = ProfilingRenderer::CapturePerformanceTimingSummary(
		{ "ImageBasedLighting", "AdaptiveBrightness", "Upscaling", "NeuralRendering", "ScreenSpaceShadows", "TruePBR", "Upscaling" }, false);
	Check(summary.features.size() == 6 && std::abs(summary.gpuTotalMs - 27) < .00001f && std::abs(summary.cpuTotalMs - 2.7f) < .00001f,
		"Summary omitted aliased scopes, double-counted nesting or included shared shading");
	Check(!summary.features.at("TruePBR").hasGpu && !summary.features.at("TruePBR").hasCpu,
		"Shared shading was attributed as owned feature cost");
	for (const auto& [feature, totals] : summary.features) {
		const auto gpu = ProfilingRenderer::CollectFeatureTimingData(feature, false);
		const auto cpu = ProfilingRenderer::CollectFeatureTimingData(feature, true);
		Check(std::abs(totals.gpuAvgMs - gpu.totalAvg) < .00001f && std::abs(totals.cpuAvgMs - cpu.totalAvg) < .00001f,
			"Feature page and tuning summary disagree on ownership");
	}
	Check(summary.features.at("Upscaling").gpuAvgMs == 10 && summary.features.at("NeuralRendering").gpuAvgMs == 5,
		"Upscaling includes separately owned neural rendering work");
	globals::source.results.front().activeGpu = globals::source.results.front().activeCpu = false;
	const auto intermittent = ProfilingRenderer::CapturePerformanceTimingSummary({ "ImageBasedLighting" }, false);
	Check(intermittent.features.at("ImageBasedLighting").hasGpu && intermittent.features.at("ImageBasedLighting").hasCpu &&
			  std::abs(intermittent.gpuTotalMs - 2) < .00001f && std::abs(intermittent.cpuTotalMs - .2f) < .00001f,
		"Tuning dropped an intermittent pass with retained rolling samples");
	const auto aggregate = ProfilingRenderer::CapturePerformanceTimingSummary({}, false);
	Check(std::abs(aggregate.gpuTotalMs - 47) < .00001f && std::abs(aggregate.cpuTotalMs - 4.7f) < .00001f,
		"Unfiltered summary lost shared or intermittent rendering context");
	Check(globals::source.requests == requests, "Passive summary started a capture");
	globals::source.ClearTimers();
}

static void TestCpuOnlyHistoryReset()
{
	globals::source.ClearTimers();
	globals::source.gpuCaptureActive = false;
	AddTimer("TerrainTessellation::PrepareFrame", -1, 5);
	for (uint32_t frame = 0; frame < Util::GraphSampleGate::kWarmupFrames + 2; ++frame)
		Draw("TerrainTessellation", 2);
	auto& graph = ProfilingRenderer::featureGraphs.at("TerrainTessellation").cpuGraph;
	Check(graph.GetPeakFrameTime() > 0, "CPU-only terrain graph did not acquire samples");
	++globals::source.retirements;
	Draw("TerrainTessellation", 2);
	Check(graph.GetPeakFrameTime() > 0, "Retiring an unrelated timer erased the terrain graph");
	globals::source.ClearTimers();
	AddTimer("TerrainTessellation::PrepareFrame", -1, 1);
	Draw("TerrainTessellation", 2);
	Check(std::abs(ProfilingRenderer::featureStatistics["TerrainTessellation"][1].data.totalAvg - 1) < .00001f && graph.GetPeakFrameTime() == 0,
		"CPU-only history reset retained old terrain measurements or graph samples");
	globals::source.gpuCaptureActive = true;
}

static void TestSharedTimingGraphs()
{
	globals::source.ClearTimers();
	ProfilingRenderer::featureStatistics.clear();
	ProfilingRenderer::featureGraphs.clear();
	AddTimer("SharedScene::DirectionalShadows", 2, .2f);
	for (const int mode : { 1, 2 }) {
		std::string text;
		for (uint32_t frame = 0; frame < Util::GraphSampleGate::kWarmupFrames + 2; ++frame)
			text = Draw("InteriorSun", mode);
		const auto graph = ProfilingRenderer::featureGraphs.find("InteriorSun::shared");
		Check(graph != ProfilingRenderer::featureGraphs.end(), "shared timing table has no graph");
		const auto milliseconds = (mode == 2 ? graph->second.cpuGraph : graph->second.gpuGraph).GetTotalTaskTime(0) * 1000;
		Check(std::abs(milliseconds - (mode == 2 ? .2f : 2.0f)) < .0001f, "shared GPU/CPU graph does not show its averaged pass timings");
		Check(!text.contains("Instrumented subtotal") && !text.contains("Instrumented average"), "shared graph claims an isolated feature cost");
		if (mode == 2)
			Check(text.contains("No CPU samples in this section.") && text.contains("0.200"),
				"empty owned CPU section obscures the separate shared-pass measurements");
	}
	for (uint32_t frame = 0; frame < Util::GraphSampleGate::kWarmupFrames + 2; ++frame)
		Draw("InteriorSun", -1);
	auto& summary = ProfilingRenderer::featureGraphs.at("InteriorSun::shared");
	Check(std::abs(summary.gpuGraph.GetTotalTaskTime(0) - .002f) < .000001f &&
			  std::abs(summary.cpuGraph.GetTotalTaskTime(0) - .0002f) < .000001f,
		"tuning summary does not render both shared timing graphs");
}

static void TestStableFeatureRows()
{
	globals::source.ClearTimers();
	ProfilingRenderer::featureStatistics.clear();
	AddTimer("ScreenSpaceShadows::RayMarch (Left Eye)", 2, .2f);
	AddTimer("DynamicCubemaps::UpdateCubemap", 4, .4f);
	std::array<float, 60> intermittent{};
	std::fill_n(intermittent.begin(), 30, 2.0f);
	auto& intermittentPass = globals::source.results.front();
	intermittentPass.historyBuffer = intermittent.data();
	intermittentPass.activeGpu = intermittentPass.activeCpu = false;
	intermittentPass.gpuTimeMs = 99.0f;
	Draw("VR", 1);
	auto& cache = ProfilingRenderer::featureStatistics["VR::shared"][0];
	Check(cache.data.entries.size() == 2 && std::abs(cache.data.entries[0].avgMs - 1.0f) < .00001f,
		"intermittent pass vanished or stopped using its rolling mean including zero frames");
	const auto firstKey = cache.data.entries[0].colorKey;
	const auto firstColor = ProfilingRenderer::GetGroupColor(firstKey);
	const auto secondKey = cache.data.entries[1].colorKey;
	intermittent.fill(3.0f);
	std::reverse(globals::source.results.begin(), globals::source.results.end());
	Draw("VR", 1);
	Check(std::abs(cache.data.entries[0].avgMs - 1.0f) < .00001f,
		"pass order/activity bypassed the statistics refresh cadence");
	cache.updatedAt -= kStatsRefreshSeconds;
	Draw("VR", 1);
	Check(cache.data.entries[0].colorKey == firstKey && cache.data.entries[1].colorKey == secondKey &&
			  std::abs(cache.data.entries[0].avgMs - 3.0f) < .00001f && ProfilingRenderer::GetGroupColor(firstKey) == firstColor,
		"refresh changed pass positions/colours or failed to update the rolling mean");
	globals::source.results.pop_back();
	cache.updatedAt -= kStatsRefreshSeconds;
	Draw("VR", 1);
	Check(cache.data.entries.size() == 2 && !cache.data.entries[0].hasSamples && cache.data.entries[0].avgMs == 0.0f &&
			  cache.data.entries[1].colorKey == secondKey && cache.data.entries[1].hasSamples,
		"retired pass removed a row or retained a stale measured value");
	AddTimer("Deferred::DeferredComposite", 1, .1f);
	cache.updatedAt -= kStatsRefreshSeconds;
	Draw("VR", 1);
	Check(cache.data.entries.size() == 3 && cache.data.entries[0].colorKey == firstKey &&
			  cache.data.entries[1].colorKey == secondKey && cache.data.entries[2].colorKey == "Deferred::DeferredComposite",
		"new pass displaced existing rows instead of appending");
	globals::source.ClearTimers();
	Draw("VR", 1);
	Check(std::ranges::none_of(cache.data.entries, [](const auto& entry) { return entry.hasSamples; }),
		"capture reset retained old measurements");
	ProfilingRenderer::featureStatistics.clear();
}

static void TestTerrainTessellationTimings()
{
	globals::source.ClearTimers();
	ProfilingRenderer::featureStatistics.clear();
	for (const char* pass : { "Material", "Depth", "OffsetDepth", "ShadowMap", "ShadowMask", "Utility", "Decal" })
		AddTimer(std::string("TerrainTessellation::") + pass, 1, .1f);
	AddTimer("TerrainTessellation::PrepareFrame", -1, .4f);
	AddTimer("TerrainBlending::TerrainPasses", 8, 2);
	AddTimer("TerrainTessellationOther::Draw", 4, 1);
	const auto gpu = ProfilingRenderer::CollectFeatureTimingData("TerrainTessellation", false);
	const auto cpu = ProfilingRenderer::CollectFeatureTimingData("TerrainTessellation", true);
	Check(gpu.entries.size() == 7 && std::abs(gpu.totalAvg - 7) < .00001f,
		"Terrain GPU view omitted a pass or included CPU preparation/shared blending");
	Check(cpu.entries.size() == 8 && std::abs(cpu.totalAvg - 1.1f) < .00001f,
		"Terrain CPU view omitted frame preparation or included unrelated work");
	Check(Draw("TerrainTessellation", 1).contains("Decal"), "Terrain pass did not reach its feature table");
	Check(globals::source.requestedMode == Profiler::CaptureMode::GPU, "Terrain GPU view requested CPU timing");
	Check(MenuUI::offeredHelp.contains("on/off comparison"), "Terrain coverage mislabeled draw time as isolated tessellation cost");
	globals::source.results.clear();
	AddTimer("TerrainTessellation::Material", 2.5f, .2f);
	AddTimer("TerrainTessellation::Depth", .5f, .1f);
	AddTimer("TerrainTessellation::PrepareFrame", -1, .6f);
	GImGui->Time += 1;
	Draw("TerrainTessellation", 1);
	const auto& refreshed = ProfilingRenderer::featureStatistics["TerrainTessellation"][0].data;
	Check(std::abs(refreshed.totalAvg - 3.0f) < .00001f &&
			  std::ranges::count_if(refreshed.entries, [](const auto& entry) { return entry.hasSamples; }) == 2,
		"Terrain GPU rows retained old timings or stale passes after the scene changed");
	Draw("TerrainTessellation", 2);
	Check(globals::source.requestedMode == Profiler::CaptureMode::CPU, "Terrain CPU view requested GPU timing");
	const auto requests = globals::source.requests;
	Draw("TerrainTessellation", 0);
	Check(globals::source.requests == requests, "Turning terrain profiling off requested more capture");
	Draw("DynamicCubemaps", 1);
	Check(globals::source.requestedMode == Profiler::CaptureMode::GPU, "Terrain mode policy changed an existing feature's capture policy");
	globals::source.ClearTimers();
	ProfilingRenderer::featureStatistics.clear();
}

int main()
{
	try {
		ImGui::CreateContext();
		auto& io = ImGui::GetIO();
		io.DisplaySize = { 1500, 1000 };
		io.DeltaTime = 1.0f / 60;
		io.IniFilename = nullptr;
		unsigned char* pixels;
		int width, height;
		io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);

		for (const auto& view : Util::FeatureProfiling::views)
			Check(ProfilingRenderer::CanProfileFeature(view.feature), "registered view is hidden before samples exist");
		Check(!ProfilingRenderer::GetProfilingDisabledReason() && ProfilingRenderer::featureTimingModes.empty() && globals::source.requests == 0, "overview availability query must not create modes or start capture");
		Check(Draw("ImageBasedLighting", 0).contains("profiling is off"), "feature off mode starts profiling");
		Draw("ImageBasedLighting", 1);
		globals::source.enabled = false;
		const auto inactiveRequests = globals::source.requests;
		const auto inactiveChoices = MenuUI::choiceDraws;
		const auto retainedModes = ProfilingRenderer::featureTimingModes;
		Check(ProfilingRenderer::GetProfilingDisabledReason(), "globally disabled profiling appears available");
		for (const auto& view : Util::FeatureProfiling::views)
			for (const int mode : { 0, 1, 2 })
				Check(Draw(std::string(view.feature).c_str(), mode).contains("Performance > Profiling"), "disabled feature view must explain the main profiling switch");
		Check(!globals::source.enabled && globals::source.enableWrites == 0 && globals::source.requests == inactiveRequests && MenuUI::choiceDraws == inactiveChoices && ProfilingRenderer::featureTimingModes == retainedModes, "disabled feature views must not change modes, expose controls, start capture or enable the main switch");
		globals::source.enabled = true;
		Draw("ImageBasedLighting", 1, 1500, 13, false);
		Check(globals::source.requests > inactiveRequests && ProfilingRenderer::featureTimingModes == retainedModes, "main-switch reactivation preserves the feature timing mode");
		for (const auto& view : Util::FeatureProfiling::views) {
			Draw(std::string(view.feature).c_str(), 2);
			Check(globals::source.requestedMode == Profiler::CaptureMode::CPU, "CPU feature view requested GPU timestamp work");
			Draw(std::string(view.feature).c_str(), 1);
			Check(globals::source.requestedMode == Profiler::CaptureMode::GPU, "GPU feature view requested CPU timing work");
		}
		Draw("ImageBasedLighting", 2);
		Check(ProfilingRenderer::featureTimingModes.at("ImageBasedLighting") == ProfilingRenderer::FeatureTimingMode::CPU && globals::source.enableWrites == 0, "feature mode selection must not write the main profiling switch");
		globals::source.initialized = false;
		Check(ProfilingRenderer::GetProfilingDisabledReason(), "uninitialized profiling appears available");
		globals::profiler = nullptr;
		Check(ProfilingRenderer::GetProfilingDisabledReason(), "missing profiler appears available");
		for (const auto& view : Util::FeatureProfiling::views)
			Check(ProfilingRenderer::CanProfileFeature(view.feature), "missing profiler hides a registered view");
		globals::profiler = &globals::source;
		globals::source.initialized = true;
		// NR uses two timer namespaces; unrelated upscaling and lookalike names stay excluded.
		for (const char* evaluation : { "Upscaling::DLSSNeuralRendering", "Upscaling::DLSSNeuralRenderingStereo", "Upscaling::DLSSNeuralRenderingSequentialStereo" }) {
			globals::source.ClearTimers();
			AddTimer("Upscaling::DLSS", 4, .4f);
			AddTimer(evaluation, 2, .2f, 0, 0);
			Check(ProfilingRenderer::HasFeatureTimers("NeuralRendering"), "NR evaluation alone does not expose live feature timings");
			const auto gpu = ProfilingRenderer::CollectFeatureTimingData(std::string("NeuralRendering"), false);
			const auto cpu = ProfilingRenderer::CollectFeatureTimingData(std::string("NeuralRendering"), true);
			Check(gpu.entries.size() == 1 && gpu.entries[0].colorKey == evaluation && std::abs(gpu.totalAvg - 2) < .00001f,
				"NR GPU evaluation nested in Upscaling is missing or includes ordinary DLSS cost");
			Check(cpu.entries.size() == 1 && std::abs(cpu.totalAvg - .2f) < .00001f,
				"NR CPU submission timing is missing from its view");
			Draw("NeuralRendering", 1);
			Check(Draw("NeuralRendering", 1).contains(evaluation), "NR evaluation does not reach the profiling table");
		}
		globals::source.externalGpuTimings.push_back({ "NeuralRendering::Inference", {}, 1 });
		for (int frame = 0; frame < 60; ++frame)
			globals::source.externalGpuTimings.back().history.PushSample(1.25f);
		for (int frame = 0; frame <= static_cast<int>(std::ceil(kStatsRefreshSeconds / ImGui::GetIO().DeltaTime)); ++frame)
			Draw("NeuralRendering", 1);
		for (const auto panelWidth : { 600.f, 1500.f }) {
			const auto gpuText = Draw("NeuralRendering", 1, panelWidth);
			Check(gpuText.contains("NR inference GPU timings (D3D12, ms)") && gpuText.contains("1.250"), "independent NR inference timing is missing from the GPU view");
			Check(globals::source.requestedMode == Profiler::CaptureMode::GPU, "NR GPU view requests CPU timing unnecessarily");
			const auto cpuText = Draw("NeuralRendering", 2, panelWidth);
			Check(!cpuText.contains("NR inference GPU timings") && globals::source.requestedMode == Profiler::CaptureMode::CPU, "NR CPU-only view records or displays inference GPU timing");
		}
		const auto offRequests = globals::source.requests;
		Draw("NeuralRendering", 0);
		Check(globals::source.requests == offRequests, "NR off mode still requests capture");
		globals::source.externalGpuTimings.clear();
		globals::source.ClearTimers();
		AddTimer("Upscaling::NeuralFinalLdrPreUi", .1f, .01f, 3.6f, .36f);
		AddTimer("Upscaling::DLSSNeuralRenderingStereo", 2, .2f, 0, 0);
		AddTimer("Upscaling::NRColorPrepare", .3f, .03f, 0, 0);
		AddTimer("Upscaling::NRColorReconstruct", .4f, .04f, 0, 0);
		AddTimer("Upscaling::DLSS5CharacterMask", .5f, .05f, 0, 0);
		AddTimer("NeuralRendering::ActorProtection", .2f, .02f, .3f, .03f);
		AddTimer("NeuralRendering::ModelResolutionPrepare", .1f, .01f, 0, 0);
		AddTimer("Upscaling::DLSS5CharacterRoiSetup", -1, .06f, -1, 0);
		AddTimer("Upscaling::DLSS", 10, 1);
		AddTimer("Upscaling::FoveatedMaskVisualization", 20, 2);
		AddTimer("Upscaling::DLSSNeuralRenderingOther", 30, 3);
		AddTimer("NeuralRenderingExtra::Pass", 40, 4);
		const auto nrGpu = ProfilingRenderer::CollectFeatureTimingData(std::string("NeuralRendering"), false);
		const auto nrCpu = ProfilingRenderer::CollectFeatureTimingData(std::string("NeuralRendering"), true);
		Check(nrGpu.entries.size() == 7 && std::abs(nrGpu.totalAvg - 3.6f) < .00001f && std::abs(nrGpu.totalP95 - 3.6f) < .00001f && std::abs(nrGpu.totalP99 - 3.6f) < .00001f,
			"nested NR GPU passes are omitted or counted more than once");
		Check(nrCpu.entries.size() == 8 && std::abs(nrCpu.totalAvg - .42f) < .00001f,
			"NR CPU-only actor preparation is lost or unrelated upscaling leaked into the subtotal");
		globals::source.ClearTimers();
		AddTimer("Upscaling::DLSS", 1, .1f);
		AddTimer("Upscaling::DLSSNeuralRenderingOther", 1, .1f);
		Check(!ProfilingRenderer::HasFeatureTimers("NeuralRendering") && ProfilingRenderer::CollectFeatureTimingData(std::string("NeuralRendering"), false).entries.empty(),
			"NR matching accepts ordinary upscaling or similarly named effects");
		globals::source.ClearTimers();
		AddTimer("IBL::EnvDiffuseIBL", .2f, .01f);
		AddTimer("UnderwaterDepthOfField::InputFog", .3f, .02f);
		AddTimer("Water::Horizon", .4f, .03f);
		AddTimer("Water::HorizonHaze", .1f, .01f);
		AddTimer("Wetterness::UpdateWeatherState", -1, .01f);
		AddTimer("InteriorSun::PrepareShadowJobs", -1, .03f, -1, .04f);
		AddTimer("InteriorSun::SelectShadowCasters", -1, .01f, -1, 0);
		AddTimer("CloudShadows::CopyCubemap", .02f, .001f);
		AddTimer("SharedScene::World", 8, .8f, 20, 2);
		AddTimer("SharedScene::DirectionalShadows", 2, .2f);
		AddTimer("Water::RenderWaterEffects", 1, .1f);
		AddTimer("Grass::Legacy", .7f, .07f);
		AddTimer("Deferred::DeferredComposite", .5f, .05f);
		AddTimer("VR::StereoBlend", .4f, .04f);
		AddTimer("ScreenSpaceGI::GI", .6f, .06f);
		AddTimer("Screenshot::Stage", 3, .3f);

		Draw("ImageBasedLighting", 1);
		Check(Draw("ImageBasedLighting", 1).contains("EnvDiffuseIBL"), "IBL page does not display its mapped timer");
		const auto adaptiveBalance = Draw("AdaptiveBrightness", 1);
		Check(adaptiveBalance.contains("InputFog") && adaptiveBalance.contains("Water::Horizon") && adaptiveBalance.contains("Water::HorizonHaze") &&
				  !adaptiveBalance.contains("RenderWaterEffects") && MenuUI::offeredHelp.contains("Underwater DOF correction") &&
				  MenuUI::offeredHelp.contains("Water Horizon"),
			"Visuals must describe its DOF and hosted horizon timing scopes");
		const auto visualsGpu = ProfilingRenderer::CollectFeatureTimingData(std::string("AdaptiveBrightness"), false);
		const auto visualsCpu = ProfilingRenderer::CollectFeatureTimingData(std::string("AdaptiveBrightness"), true);
		Check(visualsGpu.entries.size() == 3 && std::abs(visualsGpu.totalAvg - .8f) < .00001f &&
				  visualsCpu.entries.size() == 3 && std::abs(visualsCpu.totalAvg - .06f) < .00001f,
			"Visuals subtotal must include both horizon passes once and exclude native water");
		const auto gpuWetness = Draw("Wetterness", 1);
		Check(gpuWetness.contains("Shared GPU pass timings") && gpuWetness.contains("SharedScene::World") && !gpuWetness.contains("Instrumented subtotal") && !gpuWetness.contains("UpdateWeatherState"), "wetness shared GPU passes were presented as owned cost");
		const auto cpuWetness = Draw("Wetterness", 2);
		Check(cpuWetness.contains("UpdateWeatherState") && cpuWetness.contains("Shared CPU pass timings"), "wetness CPU updates or shared context are missing");
		const auto ownedCpu = ProfilingRenderer::CollectFeatureTimingData(std::string("Wetterness"), true);
		Check(std::abs(ownedCpu.totalAvg - .01f) < .00001f, "wetness CPU subtotal includes unrelated shared rendering time");
		Check(ProfilingRenderer::CollectFeatureTimingData(std::string("Wetterness"), false).entries.empty(), "CPU-only update produced an owned GPU timer");
		Check(Draw("InteriorSun", 2).contains("PrepareShadowJobs"), "interior shadow job timing is missing");
		const auto shadowCpu = ProfilingRenderer::CollectFeatureTimingData(std::string("InteriorSun"), true);
		Check(shadowCpu.entries.size() == 2 && std::abs(shadowCpu.totalAvg - .04f) < .00001f, "nested caster selection double-counted in CPU subtotal");
		const auto shared = ProfilingRenderer::CollectFeatureTimingData(
			std::vector<std::string>{ "SharedScene::World", "Deferred::DeferredComposite" }, false, true, ProfilingRenderer::TimingAttribution::Shared);
		Check(shared.entries.size() == 2 && shared.totalAvg == 0 && shared.totalP95 == 0 && shared.totalP99 == 0, "shared stages produced an aggregate feature cost");
		Check(shared.maxAvg == 8 && shared.maxP95 == 8 && shared.maxP99 == 8, "shared table heat colours include an invisible inclusive aggregate");
		Check(Draw("InteriorSun", 1).contains("DirectionalShadows"), "interior sun shared GPU shadow timing is missing");
		Check(Draw("CloudShadows", 1).contains("CopyCubemap"), "cloud copy timing is missing");
		for (const auto feature : { "TruePBR", "ExtendedMaterials", "DetailMaps", "TerrainVariation", "ExtendedTranslucency", "FoliageLighting", "GrassLighting", "HairSpecular", "WaterEffects", "Skin", "LinearLighting", "InverseSquareLighting", "LODBlending", "TerrainHelper", "UnifiedWater" }) {
			const auto output = Draw(feature, 1);
			Check(output.contains("Shared GPU pass timings") && !output.contains("Instrumented subtotal"), "shared shader page claims a feature cost subtotal");
		}
		const auto vr = Draw("VR", 1);
		Check(vr.contains("StereoBlend") && vr.contains("ScreenSpaceGI::GI") && MenuUI::offeredHelp.contains("Partial VR timings"), "VR lost stereo or partial shared coverage");
		Draw("TruePBR", -1, 650, 27);
		Draw("TruePBR", -1, 650, 27);
		Draw("TruePBR", -1, 350, 27);
		Draw("TruePBR", -1, 350, 27);
		const auto summaryRequests = globals::source.requests;
		const auto integrated = Draw("Wetterness", -1);
		Check(integrated.contains("Shared GPU pass timings") && integrated.contains("Feature CPU timings"), "measurement summary lost CPU or shared GPU attribution");
		Check(integrated.contains("Instrumented average: 0.010 ms"), "summary average includes shared rendering cost");
		Check(Draw("TruePBR", -1).contains("Shared CPU pass timings") && !Draw("TruePBR", -1).contains("Instrumented average"), "shared-only summary claims an isolated feature cost");
		int sharedTables = 0;
		for (int i = 0; i < GImGui->Tables.GetBufSize(); ++i) {
			const auto* table = GImGui->Tables.GetByIndex(i);
			if (table && table->LastFrameActive == ImGui::GetFrameCount())
				++sharedTables;
		}
		Check(sharedTables == 2, "CPU and GPU summaries must retain independent table identities");
		Check(Draw("ImageBasedLighting", -1).contains("Feature GPU timings") && Draw("ImageBasedLighting", -1).contains("Feature CPU timings"), "summary must display both owned profiles");
		Check(globals::source.requests == summaryRequests, "summary must leave capture ownership to its measurement suite");
		globals::source.enabled = false;
		Check(Draw("ImageBasedLighting", -1).contains("Performance > Profiling") && !globals::source.enabled, "performance summaries display the main-switch explanation instead of stale timings while profiling is off");
		const auto disabledRequests = globals::source.requests;
		const auto visualsOff = Draw("AdaptiveBrightness", -1);
		Check(visualsOff.contains("Performance > Profiling") && !visualsOff.contains("Water::Horizon") &&
				  globals::source.requests == disabledRequests && !globals::source.enabled,
			"Visuals must not show retained horizon timings or start capture when profiling is off");
		globals::source.enabled = true;
		Check(Draw("Screenshot", -1).empty(), "excluded feature reopened the performance summary");
		AddTimer("TextureStreaming::Upload", .1f, .01f);
		const auto requests = globals::source.requests;
		Check(!Util::FeatureProfiling::Find("TextureStreaming") && !ProfilingRenderer::CanProfileFeature("TextureStreaming") && !ProfilingRenderer::HasFeatureTimers("TextureStreaming"), "retained texture upload samples reopened profiling");
		Check(Draw("TextureStreaming", 1).empty() && Draw("TextureStreaming", -1).empty() && globals::source.requests == requests, "excluded texture streaming started profiling or displayed timing controls");
		Check(Draw("Screenshot", 1).empty() && !ProfilingRenderer::HasFeatureTimers("Screenshot"), "stale screenshot samples reopened profiling");
		Check(Draw("Wetterness", 0).contains("profiling is off") && globals::source.requests == requests, "off mode or excluded feature requested capture");
		const auto retained = globals::source.results;
		globals::source.ClearTimers();
		AddTimer("Wetterness::GpuOnly", .5f, -1);
		Check(!ProfilingRenderer::HasFeatureTimers("Wetterness"), "CPU-only ownership accepted unrelated GPU samples");
		globals::source.ClearTimers();
		AddTimer("IBLExtra::Pass", .5f, .1f);
		Check(!ProfilingRenderer::HasFeatureTimers("ImageBasedLighting"), "feature mapping crossed a timer namespace boundary");
		Draw("ImageBasedLighting", 1);
		Check(std::ranges::none_of(ProfilingRenderer::featureStatistics["ImageBasedLighting"][0].data.entries, [](const auto& entry) { return entry.hasSamples; }), "empty mapped view retained measured values");
		std::string label;
		Check(!TryMatchTimingPrefix("", "", true, label), "empty timer name matched an empty feature prefix");
		globals::source.results = retained;
		globals::source.initialized = false;
		const auto unavailableRequests = globals::source.requests;
		Check(Draw("Wetterness", 1).contains("Profiler is unavailable"), "uninitialized profiler requested capture");
		Check(!ProfilingRenderer::HasFeatureTimers("AdaptiveBrightness"), "uninitialized profiler exposed retained samples");
		Check(ProfilingRenderer::CollectFeatureTimingData(std::string("AdaptiveBrightness"), false).entries.empty(), "uninitialized profiler returned stale samples");
		globals::profiler = nullptr;
		Check(Draw("ImageBasedLighting", 1).contains("Profiler is unavailable"), "missing profiler crashed a registered view");
		Check(Draw("ImageBasedLighting", -1).contains("Profiler is unavailable"), "missing profiler crashed the integrated summary");
		Check(ProfilingRenderer::CollectFeatureTimingData(std::string("ImageBasedLighting"), false).entries.empty(), "missing profiler was dereferenced by timing collection");
		Check(!ProfilingRenderer::RenderFeatureSwitches(), "missing profiler rendered switches");
		Check(globals::source.requests == unavailableRequests, "unavailable profiler received capture requests");
		globals::profiler = &globals::source;
		globals::source.initialized = true;
		TestMetricCounterLayout();
		TestFeatureHeaderCounters();
		TestFeatureSwitches();
		TestStableFeatureRows();
		TestImmediateCpuAndReset();
		TestSummaryOwnership();
		TestTerrainTessellationTimings();
		TestCpuOnlyHistoryReset();
		TestSharedTimingGraphs();
		TestAggregateHistory();
		ImGui::DestroyContext();
		std::cout << "Feature profiling attribution and native UI checks passed\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
