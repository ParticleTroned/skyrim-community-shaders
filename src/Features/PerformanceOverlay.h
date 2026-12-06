#pragma once

#include "Menu.h"
#include "OverlayFeature.h"
#include "PerformanceOverlay/ABTesting/ABTestAggregator.h"
#include "PerformanceOverlay/DrawCallRow.h"
#include "PerformanceOverlay/FrameStatistics.h"
#include "PerformanceOverlay/FrameTiming.h"
#include "Utils/GraphSampleGate.h"
#include "Utils/PerfUtils.h"
#include <nlohmann/json.hpp>
#include <unordered_map>
#include <variant>

// Special shader type enum for summary rows
enum class SpecialShaderType
{
	Total = -1,
	Other = -2,
	CSPasses = -3
};

// Constants for special draw call values
static constexpr int kDrawCallsNotApplicable = -1;  // Special value to indicate draw calls are not applicable

struct ShaderRow
{
	std::string label;
	int type;
	std::string tooltip;
};

// Legend and configuration structures
struct ColumnLegend
{
	std::string header;
	Util::ColoredTextLines tooltip;
};

struct ABTestLegends
{
	ColumnLegend shaderType;
	ColumnLegend aAvg;
	ColumnLegend bAvg;
	ColumnLegend delta;
	ColumnLegend aMedian;
	ColumnLegend bMedian;
	ColumnLegend medianDelta;
};

struct DrawCallLegends
{
	ColumnLegend shaderType;
	ColumnLegend drawCalls;
	ColumnLegend frameTime;
	ColumnLegend costPerCall;
	ColumnLegend testFrameTime;
	ColumnLegend testCostPerCall;
};

struct ColumnConfig
{
	std::string header;
	std::function<void(const DrawCallRow&, int colIdx)> cellRender;
	std::function<bool(const DrawCallRow&, const DrawCallRow&, bool)> sortFunc;
	std::function<void()> headerTooltip;
};

template <typename T>
class CircularBuffer
{
	std::vector<T> data = {};
	size_t headIdx = 0;

public:
	CircularBuffer(size_t size)
	{
		size = std::max((size_t)1, size);
		data.resize(size);
	}
	CircularBuffer() :
		CircularBuffer(1) {}

	void Resize(size_t newSize)
	{
		if (data.size() == newSize)
			return;
		data.resize(newSize);
		if (headIdx >= newSize)
			headIdx = 0;
	}

	void Push(const T& val)
	{
		data[headIdx++] = val;
		if (headIdx >= data.size())
			headIdx = 0;
	}

	std::span<const T> GetData() const { return { data }; }
	size_t GetHeadIdx() const { return headIdx; }
};

struct PerformanceOverlay : OverlayFeature
{
	static constexpr const char* kOverlayWindowName = "Performance Overlay";

	// ============================================================================
	// VIRTUAL OVERRIDES (Feature.h interface)
	// ============================================================================
	std::string GetName() override { return "Performance Overlay"; }
	std::string GetShortName() override { return "PerformanceOverlay"; }
	virtual bool SupportsVR() override { return true; }
	virtual bool IsCore() const override { return true; }
	virtual bool IsInMenu() const override { return true; }
	bool IsOverlayVisible() const override { return settings.ShowInOverlay; }
	bool RequiresGlobalOverlayToggle() const override { return true; }
	const char* GetOverlayWindowName() const override { return kOverlayWindowName; }
	bool HideFromDesktopWhenSubmittedToVR() const override;
	virtual std::pair<std::string, std::vector<std::string>> GetFeatureSummary() override;
	SettingsHeaderStatus GetSettingsHeaderStatus() const override;
	void DrawSettingsEnabledControl() override;
	bool SupportsPerformanceProfileToggle() const override { return true; }
	bool IsPerformanceCostMeasurementEnabled() const override { return settings.ShowInOverlay; }
	void SetPerformanceCostMeasurementEnabled(bool value) override { settings.ShowInOverlay = value; }

	virtual void DrawSettings() override;
	virtual void DataLoaded() override;
	void DrawOverlay() override;
	/** Shared opt-in control and view for the main Profiling page. */
	void DrawRenderTargetProfiling();
	/** Commit this frame's visible-view requests after the UI, cancelling hidden views. */
	void UpdateRenderTargetCapture();
	/** Runtime toggle; disabling immediately releases target queries and histories. */
	void SetRenderTargetsEnabled(bool enabled);
#ifdef DEVBENCH_BRIDGE_ENABLED
	/** Owner-thread inspection; does not request background capture. */
	json GetRenderTargetDiagnostics() const;
	/** Owner-thread snapshot of visible render-frame statistics; never starts collection. */
	json GetFrameStatisticsDiagnostics() const;
#endif
	// Settings persistence and defaults
	void SaveSettings(json& j) override;
	void LoadSettings(json& j) override;
	void RestoreDefaultSettings() override;
	void ResetWindowLayout();

	// ============================================================================
	// CORE PERFORMANCE DISPLAY FUNCTIONS
	// ============================================================================
	/** Samples each render frame once, updates smoothed readouts, and gates graph history after gaps. */
	void UpdateGraphValues();
	/** Enables statistics only for the visible FPS view, independently of A/B timing. */
	void SetFrameStatisticsVisible(bool visible) { state.frameStatistics.SetActive(visible); }
	void DrawFPS();
	void DrawVRAM();
	void DrawPostFGFrameTimeGraph();

	// ============================================================================
	// A/B TESTING FUNCTIONS
	// ============================================================================
	void DrawABTestSection();
	/** Invalidate cached presentation data when a new A/B configuration pair starts. */
	void ClearABTestSettingsDiff();
	void DrawABTestResultsTable();
	void DrawABTestStatisticalValidity(const Menu::ThemeSettings& theme, const ABTestAggregator& aggregator) const;
	void ConvertABTestResultsToRows(const std::vector<AggregatedDrawCallStats>& results, std::vector<DrawCallRow>& mainRows, std::vector<DrawCallRow>& summaryRows) const;
	ABTestLegends BuildABTestLegends(const Menu::ThemeSettings& theme) const;
	std::vector<ColumnConfig> BuildABTestResultsTableColumns(const Menu::ThemeSettings& theme, const ABTestLegends& legends) const;
	static ABTestAggregator& GetABTestAggregator();

	// ============================================================================
	// TABLE BUILDING AND RENDERING FUNCTIONS
	// ============================================================================
	void DrawDrawCallsTable(const std::vector<DrawCallRow>& mainRows, const std::vector<DrawCallRow>& summaryRows);
	DrawCallLegends BuildDrawCallLegends(const Menu::ThemeSettings& theme, bool anyTestData) const;
	std::vector<ColumnConfig> BuildDrawCallTableColumns(const Menu::ThemeSettings& theme, const DrawCallLegends& legends, bool anyTestData);
	std::pair<std::vector<DrawCallRow>, std::vector<DrawCallRow>> BuildDrawCallRows(bool a_measurement = false) const;
	std::function<void(int, int, const DrawCallRow&)> CreateTableRowHandler(const std::vector<ColumnConfig>& columns);

	// ============================================================================
	// EVENT HANDLING FUNCTIONS
	// ============================================================================
	void HandleShaderToggle(const DrawCallRow& row, bool wasEnabled);
	void HandleTotalRowToggle();

	// ============================================================================
	// TEST DATA MANAGEMENT FUNCTIONS
	// ============================================================================
	void UpdateShaderTestData(int shaderType, float frameTime, float costPerCall);
	void UpdateAllShaderTestData();
	void UpdateShaderTestDataEntry(int shaderType, float frameTime, float costPerCall, float percent = 0.0f);
	void UpdateSummaryTestData(float smoothedFrameTime, float otherFrameTime, float otherPercent, float totalCostPerCall);
	std::string GetTestDataTooltip() const;

	// ============================================================================
	// PERFORMANCE OVERLAY STATE MANAGEMENT
	// ============================================================================

	struct State
	{
		// Frame time history buffers
		CircularBuffer<float> frameTimeHistory;
		CircularBuffer<float> postFGFrameTimeHistory;
		Util::GraphSampleGate graphSampleGate;
		PerformanceOverlayTiming::GraphMoments graphMoments;
		PerformanceOverlayTiming::FrameStatistics frameStatistics;

		// State flags
		bool isFrameGenerationActive = false;

		// Performance counters
		int64_t frequency = 0;
		PerformanceOverlayTiming::FrameSampler frameSampler;

		// Current frame metrics
		float frameTimeMs = 0.0f;
		float fps = 0.0f;
		float postFGFrameTimeMs = 0.0f;
		float postFGFps = 0.0f;

		// Smoothed metrics
		float smoothFps = 0.0f;
		float smoothFrameTimeMs = 0.0f;
		float postFGSmoothFps = 0.0f;
		float postFGSmoothFrameTimeMs = 0.0f;

		// Frequency shared with the manual A/B result age display.
		LARGE_INTEGER overlayTimingFrequency = { 0 };

		// Min/max tracking
		float minFrameTime = 1000.0f;
		float maxFrameTime = 0.0f;
		float smoothedMinFrameTime = 0.0f;
		float smoothedMaxFrameTime = 50.0f;
	};
	State state;

	// ============================================================================
	// SETTINGS STRUCTURE
	// ============================================================================
	struct Settings
	{
		// Performance threshold constants
		static constexpr float kSmoothingFactor = 0.15f;             // Smoothing factor: 0.1f = slow, 0.3f = fast.
		static constexpr float kFrameTimeGoodThreshold = 2.0f;       // ms - Good performance threshold
		static constexpr float kFrameTimeWarningThreshold = 5.0f;    // ms - Warning performance threshold
		static constexpr float kCostPerCallGoodThreshold = 0.05f;    // ms/call - Good cost per call threshold
		static constexpr float kCostPerCallWarningThreshold = 0.2f;  // ms/call - Warning cost per call threshold
		static constexpr float kMicrosecondThreshold = 0.01f;        // ms - Threshold for showing microseconds
		static constexpr float kPercentDisplayThreshold = 0.01f;     // Minimum percent difference to display
		static constexpr float kGraphSpreadMultiplier = 2.0f;        // Standard deviation multiplier for graph range
		static constexpr float kGraphMinSpread = 2.0f;               // ms - Minimum graph spread
		static constexpr float kGraphMaxSpread = 20.0f;              // ms - Maximum graph spread
		static constexpr float kFrameGenerationMultiplier = 2.0f;    // Estimated displayed frames per game frame
		static constexpr float kMinUpdateInterval = 0.001f;          // seconds - Minimum smoothing time
		static constexpr float kMaxUpdateInterval = 2.0f;            // seconds - Maximum smoothing time
		static constexpr float kDefaultWindowPadding = 10.0f;        // pixels - Default window padding
		static constexpr float kLabelPadding = 100.0f;               // pixels - Padding for labels
		static constexpr float kDrawCallsTableWidth = 600.0f;        // pixels - Draw calls table width
		static constexpr float kVRAMSectionWidth = 300.0f;           // pixels - VRAM section width
		static constexpr float kMinWindowHeight = 280.0f;            // pixels - Minimum height before filling available space
		static constexpr float kWindowBorderPadding = 20.0f;         // pixels - Window border padding
		static constexpr float kDefaultFrameTimeMs = 16.67f;         // ms - Default frame time (60 FPS)
		static constexpr int kMinFrameHistorySize = 120;             // 2s @ 60fps, 0.5s @ 240fps
		static constexpr int kMaxFrameHistorySize = 1800;            // 30s @ 60fps, 7.5s @ 240fps

		bool ShowInOverlay = true;  // was: Enabled
		bool ShowDrawCalls = true;
		bool ShowCSPasses = true;
		bool ShowRenderTargets = false;
		bool ShowVRAM = true;
		bool ShowFPS = true;
		bool ShowPreFGFrameTimeGraph = true;
		bool ShowPostFGFrameTimeGraph = true;
		float UpdateInterval = 0.5f;
		int FrameHistorySize = 600;  // 10s @ 60fps, 2.5s @ 240fps
		float TextSize = 1.0f;

		float BackgroundOpacity = 0.5f;
		bool ShowBorder = true;
		ImVec2 Position = ImVec2(10.f, 10.f);
		bool PositionSet = false;
	};
	Settings settings;

private:
	/** Keeps graph moments synchronized with buffer resizing. */
	void ResizeFrameHistory();
	const std::string& FrameStatisticsText();
	std::uint64_t frameStatisticsTextRevision = 0;
	std::string frameStatisticsText = "-- | 1% Low: -- (warming up)";
	void DrawRenderTargetControl();
	void DrawRenderTargets(bool profilingView);
	bool overlayRenderTargetsRequested = false;
	bool profilingRenderTargetsRequested = false;

	// ============================================================================
	// PRIVATE DATA STRUCTURES
	// ============================================================================
	struct TestData
	{
		float frameTime;
		float costPerCall;
		float percent;
	};

	enum class TestDataSource
	{
		None,
		ABTest_VariantB,
		ManualShaderToggle
	};

	// A/B testing settings diff data
	std::vector<SettingsDiffEntry> settingsDiff;
	bool settingsDiffLoaded = false;
	bool resetWindowPositionPending = false;
	bool placementDirtyPending = false;
	bool resetWindowSizePending = false;
	bool autoOffsetForShaderCompileLastFrame = false;
	void ResetWindowPosition();

	// Test data management
	void CaptureTestData();
	void ClearTestData();
	TestDataSource testDataSource = TestDataSource::None;
	LARGE_INTEGER testDataLastUpdated = { 0 };
	std::unordered_map<int, TestData> testData;
};
