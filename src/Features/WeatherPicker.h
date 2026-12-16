#pragma once

#include "OverlayFeature.h"
#include "Utils/WeatherFilter.h"
#include <span>

struct WeatherPicker : OverlayFeature
{
public:
	virtual inline std::string GetName() override { return "Weather Picker"; }
	virtual std::string GetDisplayName() override { return "Weather Picker"; }
	virtual inline std::string GetShortName() override { return "WeatherPicker"; }
	virtual inline std::string_view GetCategory() const override { return FeatureCategories::kUtility; }
	virtual bool SupportsVR() override { return true; }
	virtual bool IsCore() const override { return true; }
	virtual bool IsInMenu() const override { return true; }

	virtual inline std::pair<std::string, std::vector<std::string>> GetFeatureSummary() override
	{
		return { "Preview weather and time, and inspect weather-driven feature responses.",
			{ "Instantly switch between any weather with immediate or gradual transitions",
				"Filter weather by type (Pleasant, Cloudy, Rainy, Snow, Aurora) for easy browsing",
				"View detailed weather information including wind, precipitation, and lightning data",
				"Color-coded weather names show all weather properties at a glance",
				"Persistent overlay window for continuous weather monitoring while playing" } };
	}

	SettingsHeaderStatus GetSettingsHeaderStatus() const override;
	void DrawSettingsEnabledControl() override;
	bool SupportsPerformanceProfileToggle() const override { return true; }
	bool IsPerformanceCostMeasurementEnabled() const override { return WeatherDetailsWindow.ShowInOverlay; }
	void SetPerformanceCostMeasurementEnabled(bool value) override { SetOverlayVisible(value); }
	bool AreSettingsEnabled() const override { return true; }  // The overlay switch does not control weather editing.
	virtual void DrawSettings() override;
	virtual void DataLoaded() override;
	virtual void Prepass() override;
	virtual void LoadSettings(json& o_json) override;
	virtual void SaveSettings(json& o_json) override;
	virtual bool IsOverlayVisible() const override;

	/**
	 * Renders the standalone weather details window.
	 * @param open Pointer to the open/close state owned by the caller.
	 */
	void RenderWeatherDetailsWindow(bool* open);
	/** Whether the menu or game cursor allows interaction with weather details. */
	bool CanInteractWithDetails() const;
	void ResetWindowLayout();

	/**
	 * Displays weather info for a given weather record.
	 * @param weather Weather record to display.
	 * @param weatherPct Optional blend percentage (0-1), or -1 to hide.
	 * @param showInteractiveElements Enables interactive controls when true.
	 */
	static void DisplayWeatherInfo(RE::TESWeather* weather, float weatherPct = -1.0f, bool showInteractiveElements = true);

	/**
	 * Renders the core weather details UI section.
	 * @param showInteractiveElements Enables interactive controls when true.
	 * @param showSelectionControls Includes the weather picker above the details.
	 */
	static void RenderCoreWeatherDetails(bool showInteractiveElements = true, bool showSelectionControls = true);

	/** Renders weather analysis sections contributed by other features. */
	static void RenderFeatureWeatherAnalysis();

	/** Renders the weather controls section. */
	static void RenderWeatherControls(RE::Sky* sky);

	/** Renders the weather information display section. */
	static void RenderWeatherInformationDisplay(RE::Sky* sky, bool showInteractiveElements = true);

	struct WeatherDetailsWindowSettings
	{
		bool Enabled = false;
		bool ShowInOverlay = false;
		ImVec2 Position = ImVec2(50.f, 50.f);
		bool PositionSet = false;
	} WeatherDetailsWindow;

	/** Loaded weather records in the picker's stable display order; browsing never changes weather. */
	static std::span<RE::TESWeather* const> GetWeatherCatalog();

	static ImVec4 GetWeatherTypeColor(RE::TESWeather* weather);
	static bool RenderMultiColorWeatherName(RE::TESWeather* weather, const std::string& weatherName);
	static ImVec4 GetWeatherFlagColor(RE::TESWeather::WeatherDataFlag flag);
	static ImVec4 GetWeatherFlagColorByName(const std::string& flagName);

private:
	bool resetWindowSize = false;

	void SetOverlayVisible(bool a_enabled);
	void DrawTimeControls();
	static void DrawWeatherStatusPanel();

	static constexpr float WIND_DIRECTION_OFFSET = 30.5f;

	static inline bool s_dataAvailable = false;
	static inline bool s_weathersLoaded = false;
	static inline std::vector<RE::TESWeather*> s_allWeathers;
	static inline std::vector<RE::TESWeather*> s_filteredWeathers;
	static inline int s_selectedWeatherIdx = -1;
	static inline uint32_t s_weatherFlagFilter = Util::WeatherFilter::All;
	static inline uint32_t s_lastWeatherFlagFilter = Util::WeatherFilter::Unclassified;
	static inline bool s_accelerateWeatherChange = true;
	static inline bool s_transientAcceleratedWeatherPreview = false;
	static inline RE::TESWeather* s_cachedLastWeather = nullptr;
	static inline bool s_previousOverlayRequested = false;

	static std::string GetDisplayName(const RE::TESWeather* weather);

	struct WeatherNameComparator
	{
		bool operator()(const RE::TESWeather* a, const RE::TESWeather* b) const
		{
			return WeatherPicker::GetDisplayName(a) < WeatherPicker::GetDisplayName(b);
		}
	};

	static void DisplayWeatherBasicInfo(RE::TESWeather* weather, float weatherPct);
	static void DisplayPrecipitationInfo(RE::TESWeather* weather);
	static void DisplayLightningInfo(RE::TESWeather* weather, bool showInteractiveElements);
	static void DisplayWindInfo(RE::TESWeather* weather);

	static void EnsureWeatherListLoaded();
	static void LoadAllWeathers();
	static void UpdateFilteredWeathers();
	static int FindWeatherIndex(RE::TESWeather* targetWeather);
	static std::vector<std::string> GetWeatherFlagNames(RE::TESWeather* weather);

	void DrawOverlay() override;
};
