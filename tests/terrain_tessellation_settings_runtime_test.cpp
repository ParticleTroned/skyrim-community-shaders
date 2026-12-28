#include "Features/TerrainTessellationSettings.h"
#include "Menu/PerformanceTuningController.h"

#include <algorithm>
#include <atomic>
#include <barrier>
#include <cstdio>
#include <functional>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

using json = nlohmann::json;

struct Feature
{
	virtual ~Feature() = default;
	std::string conflictMessage;
#include "terrain_tessellation_performance_base_under_test.h"
};

struct TerrainTessellation : Feature
{
	using Settings = TerrainTessellationPolicy::Settings;
	Settings GetSettings() const;
	void SetSettings(const Settings& settings);
	void ApplySettingsPatch(const json& patch);
#include "terrain_tessellation_performance_under_test.h"
	void DrawSettingsEnabledControl();
	void DrawSettings();
	void LoadSettings(json&);
	void SaveSettings(json&);
	void RestoreDefaultSettings();
	void ValidateSettingsForSave(const json&) const;
	struct RecoveryStatus
	{
		bool retryAvailable = false, retryPending = false, restartRequired = false;
	};
	RecoveryStatus recoveryState;
	RecoveryStatus GetRecoveryStatus() const { return recoveryState; }
	bool RequestRetry()
	{
		if (!recoveryState.retryAvailable || recoveryState.retryPending || recoveryState.restartRequired)
			return false;
		recoveryState.retryPending = true;
		return true;
	}

	mutable std::mutex settingsMutex;
	Settings requested;
	std::atomic_bool requestedEnabled{ Settings{}.Enabled };
	std::atomic_bool settingsPending{ true };
};

#include "terrain_tessellation_settings_runtime_under_test.h"
bool TerrainTessellation::IsPerformanceCostMeasurementReady() const { return true; }

namespace TestUI
{
	std::string_view page = "quality", label;
	json value;
	int disabled = 0;
	bool visible = false;
	std::vector<std::string_view> notices;
	std::function<void()> afterEdit;
	template <class T>
	bool Edit(const char* name, T* destination)
	{
		visible |= label == name;
		if (disabled || label != name)
			return false;
		*destination = value.get<T>();
		if (afterEdit)
			std::exchange(afterEdit, {})();
		return true;
	}
}
constexpr int ImGuiSliderFlags_AlwaysClamp = 1;
namespace ImGui
{
	bool Button(const char* label) { return !TestUI::disabled && TestUI::label == label; }
}
struct PerformanceTuningRenderer
{
	inline static unsigned settingsChanges = 0;
	static void NotifyFeatureSettingsChanged(Feature*) { ++settingsChanges; }
};
namespace Util
{
	struct DisableGuard
	{
		bool disabled;
		explicit DisableGuard(bool active) : disabled(active) { TestUI::disabled += disabled; }
		~DisableGuard() { TestUI::disabled -= disabled; }
	};
	void AddTooltip(const char*) {}
	namespace Widgets
	{
		bool Checkbox(const char* label, bool* value) { return TestUI::Edit(label, value); }
		bool Combo(const char* label, int* value, const char*) { return TestUI::Edit(label, value); }
		template <class T>
		bool Slider(const char* label, T* value, T minimum, T maximum, int flags)
		{
			if (!TestUI::Edit(label, value))
				return false;
			// Temporary text entry is unbounded unless the caller requests clamping.
			if (flags & ImGuiSliderFlags_AlwaysClamp)
				*value = std::clamp(*value, minimum, maximum);
			return true;
		}
		bool SliderFloat(const char* label, float* value, float minimum, float maximum, const char*, int flags = 0)
		{
			return Slider(label, value, minimum, maximum, flags);
		}
		bool SliderInt(const char* label, int* value, int minimum, int maximum, const char* = "%d", int flags = 0)
		{
			return Slider(label, value, minimum, maximum, flags);
		}
	}
}
namespace MenuUI
{
	void AvailabilityNotice(const char* text) { TestUI::notices.push_back(text); }
	void SectionHeading(const char*, const char* = nullptr) {}
	struct SectionPanelScope
	{
		~SectionPanelScope() {}
	};
	struct SettingsPage
	{
		struct Section
		{
			const char *id, *title, *description, *summary;
			bool available, visible;
			const char* action;
		};
		SettingsPage(const char*, std::initializer_list<Section>) {}
		bool Is(const char* page) const { return TestUI::page == page; }
	};
}
#include "terrain_tessellation_ui_under_test.h"

namespace
{
	void Require(bool condition, const char* message)
	{
		if (!condition)
			throw std::runtime_error(message);
	}
	void TestControls()
	{
		using namespace TerrainTessellationPolicy;
		TerrainTessellation feature;
		const auto edit = [&](const char* label, const json& input, const char* field, const json& expected) {
			const auto before = feature.GetSettings();
			TestUI::notices.clear();
			TestUI::label = label;
			TestUI::value = input;
			TestUI::visible = false;
			if (TestUI::label == "Enabled")
				feature.DrawSettingsEnabledControl();
			else
				feature.DrawSettings();
			Require(feature.GetSettings() == Parse({ { field, expected } }, before), "A UI control changed the wrong setting or escaped its range");
			Require(TestUI::disabled == 0, "A control leaked its disabled state");
			Require(TestUI::visible, "The selected settings page did not render the requested control");
		};
		for (bool enabled : { true, false, true })
			edit("Enabled", enabled, "Enabled", enabled);
		for (int factor = 1; factor <= 16; ++factor)
			edit("Fixed Subdivision", factor, "FixedFactor", factor);
		edit("Fixed Subdivision", -10, "FixedFactor", 1);
		edit("Fixed Subdivision", 100, "FixedFactor", 16);
		edit("Adaptive Maximum Subdivision", 4, "AdaptiveMaxFactor", 8);
		edit("Detail Error Target", 32, "AdaptiveErrorPixels", 0.125f);
		edit("Separate Shadow Detail", false, "SeparateShadowDetail", false);
		edit("Shadow Maximum Subdivision", 2, "ShadowMaxFactor", 4);
		edit("Separate Shadow Detail", true, "SeparateShadowDetail", true);
		for (int value : { 0, 2, 4, 17 })
			edit("Shadow Maximum Subdivision", value, "ShadowMaxFactor", std::clamp(value, 1, 16));
		edit("Separate Shadow Detail", false, "SeparateShadowDetail", false);
		edit("Shadow Maximum Subdivision", 2, "ShadowMaxFactor", 16);
		edit("Method", 1, "Mode", AdaptiveMode);
		edit("Fixed Subdivision", 4, "FixedFactor", 16);
		for (int choice = 0; choice < 5; ++choice)
			edit("Adaptive Maximum Subdivision", choice, "AdaptiveMaxFactor", 1 << choice);
		struct SliderCase
		{
			const char *page, *label, *field;
			float minimum, maximum;
		};
		for (const auto& slider : {
				 SliderCase{ "quality", "Detail Error Target", "AdaptiveErrorPixels", MinimumErrorPixels, MaximumErrorPixels },
				 SliderCase{ "surface", "Smoothing Strength", "Strength", 0, 1 },
				 SliderCase{ "surface", "Curvature", "Curvature", 0, MaximumCurvature },
				 SliderCase{ "surface", "Maximum Rise", "RiseLimit", 0, MaximumRiseLimit },
				 SliderCase{ "surface", "Broad Smoothing Amount", "SmoothingAmount", 0, 1 },
				 SliderCase{ "surface", "Broad Smoothing Radius", "SmoothingRadius", 0, MaximumSmoothingRadius },
				 SliderCase{ "coverage", "Tessellation Range", "Range", 0, MaximumRange },
				 SliderCase{ "coverage", "Boundary Fade", "FadeFraction", MinimumFadeFraction, 1 } }) {
			TestUI::page = slider.page;
			for (float input : { slider.minimum, slider.maximum, (slider.minimum + slider.maximum) * 0.5f, slider.minimum - 1, slider.maximum + 1 })
				edit(slider.label, input, slider.field, std::clamp(input, slider.minimum, slider.maximum));
		}
		for (int mode : { 0, 1, 2, 1, 0, 2 })
			edit("Decal Handling", mode, "DecalMode", mode);
		for (bool enabled : { true, false, true })
			edit("Shared Chunk Borders", enabled, "SharedBorders", enabled);
		edit("Tessellation Range", 0, "Range", 0);
		edit("Boundary Fade", MinimumFadeFraction, "FadeFraction", 1);
		edit("Tessellation Range", 1024, "Range", 1024);
		edit("Boundary Fade", 0.5f, "FadeFraction", 0.5f);
		TestUI::page = "quality";
		for (bool enabled : { true, false, true })
			edit("Reuse Patch Surface", enabled, "ReusePatchSurface", enabled);
		for (bool enabled : { false, true, false, true }) {
			edit("Patch Culling", enabled, "PatchCulling", enabled);
			edit("Automatic Patch Culling", enabled, "AutomaticCulling", enabled ? enabled : feature.GetSettings().AutomaticCulling);
			edit("Aggressive Patch Culling", enabled, "AggressiveCulling", enabled ? enabled : feature.GetSettings().AggressiveCulling);
			Require(enabled || !TestUI::notices.empty(), "Disabled culling options need a visible explanation");
		}
		TestUI::page = "material";
		edit("Material Subdivision", 16, "MaterialFactor", feature.GetSettings().MaterialFactor);
		Require(!TestUI::notices.empty(), "Disabled material options need a visible explanation");
		edit("Material Displacement", true, "MaterialDisplacement", true);
		TestUI::page = "quality";
		edit("Method", FixedMode, "Mode", FixedMode);
		edit("Detail Error Target", .25f, "AdaptiveErrorPixels", .25f);
		edit("Detail Error Target", 100, "AdaptiveErrorPixels", MaximumErrorPixels);
		TestUI::page = "material";
		for (bool enabled : { false, true }) {
			edit("Automatic Material Displacement", enabled, "AutomaticMaterialDisplacement", enabled);
			edit("Aggressive Material Displacement", enabled, "AggressiveMaterialDisplacement", enabled);
		}
		edit("Material Subdivision", 0, "MaterialFactor", 4);
		edit("Material Subdivision", 100, "MaterialFactor", 16);
		edit("Material Displacement", false, "MaterialDisplacement", false);
		edit("Material Subdivision", 4, "MaterialFactor", 16);
		edit("Automatic Material Displacement", false, "AutomaticMaterialDisplacement", true);
		edit("Aggressive Material Displacement", false, "AggressiveMaterialDisplacement", true);
		TestUI::page = "quality";
		edit("Detail Error Target", .25f, "AdaptiveErrorPixels", MaximumErrorPixels);
		TestUI::page = "surface";
		for (bool enabled : { true, false, true })
			edit("Surface Normals", enabled, "SurfaceNormals", enabled);
		feature.ApplySettingsPatch({ { "Curvature", 1 }, { "SmoothingRadius", 256 }, { "SmoothingAmount", 0 } });
		TestUI::label = "Curvature";
		TestUI::value = 2;
		TestUI::afterEdit = [&] { feature.ApplySettingsPatch({ { "SurfaceNormals", false }, { "SmoothingRadius", 384 }, { "SmoothingAmount", 0.75f } }); };
		feature.DrawSettings();
		Require(feature.GetSettings().Curvature == 2 && !feature.GetSettings().SurfaceNormals && feature.GetSettings().SmoothingRadius == 384 && feature.GetSettings().SmoothingAmount == 0.75f,
			"A UI curvature edit must preserve concurrent normal and broad-smoothing changes");
		json saved;
		feature.SaveSettings(saved);
		feature.ValidateSettingsForSave(saved);
		feature.RestoreDefaultSettings();
		Require(feature.GetSettings() == Settings{} && !feature.requestedEnabled.load(), "Restore defaults did not reset the enable state coherently");
		feature.LoadSettings(saved);
		Require(feature.GetSettings() == Parse(saved) && feature.requestedEnabled.load(), "Loading saved controls lost settings or enable state");
		feature.SetPerformanceCostMeasurementEnabled(false);
		feature.RestorePerformanceToggleState(saved);
		Require(feature.GetSettings() == Parse(saved), "Performance toggles did not restore the full configuration");
	}

	void TestPerformanceRoundTrip()
	{
		TerrainTessellation terrain;
		Feature& feature = terrain;
		terrain.ApplySettingsPatch({ { "Enabled", true }, { "FixedFactor", 8 }, { "Curvature", 1.75f }, { "SharedBorders", true }, { "MaterialDisplacement", true } });
		const auto initial = terrain.GetSettings();
		std::optional<PerformanceTuningController::DisabledConfiguration> saved;
		Require(PerformanceTuningController::SetEnabled(feature, false, saved) && !terrain.GetSettings().Enabled,
			"The tuning overview failed to disable terrain");
		terrain.ApplySettingsPatch({ { "Curvature", 0.75f } });
		Require(PerformanceTuningController::SetEnabled(feature, true, saved) && !saved,
			"The tuning overview failed to restore terrain");
		Require(terrain.GetSettings() == TerrainTessellationPolicy::Parse({ { "Curvature", 0.75f } }, initial),
			"The tuning overview lost edits made while terrain was disabled");
		for (bool enabled : { true, false }) {
			feature.SetPerformanceCostMeasurementEnabled(enabled);
			const auto before = terrain.GetSettings();
			const auto state = feature.CapturePerformanceCostMeasurementState();
			Require(state.is_object() && state == feature.CapturePerformanceSettingsState(),
				"Terrain measurement and settings capture must use the same complete configuration");
			feature.SetPerformanceCostMeasurementEnabled(!enabled);
			feature.RestorePerformanceCostMeasurementState(state);
			Require(terrain.GetSettings() == before, "Measurement restoration did not restore the full terrain configuration");
		}
	}

	void TestRetryInvalidatesMeasurements()
	{
		TerrainTessellation terrain;
		terrain.recoveryState.retryAvailable = true;
		const auto before = terrain.GetSettings();
		TestUI::label = "Retry Terrain Tessellation";
		terrain.DrawSettings();
		Require(terrain.recoveryState.retryPending && PerformanceTuningRenderer::settingsChanges == 1 && terrain.GetSettings() == before,
			"UI recovery did not invalidate old tuning results while preserving settings");
		terrain.DrawSettings();
		Require(PerformanceTuningRenderer::settingsChanges == 1, "A pending UI retry invalidated measurements again");
	}
}

int main()
{
	try {
		TestControls();
		TestPerformanceRoundTrip();
		TestRetryInvalidatesMeasurements();
		TerrainTessellation feature;
		constexpr int Iterations = 2048;
		std::barrier phase(3);
		std::jthread rangeWriter([&] {
			for (int iteration = 0; iteration < Iterations; ++iteration) {
				phase.arrive_and_wait();
				feature.ApplySettingsPatch({ { "Range", 2048 + iteration }, { "SurfaceNormals", iteration % 2 != 0 }, { "Curvature", iteration % 3 },
					{ "SmoothingRadius", 128 * (1 + iteration % 4) }, { "SmoothingAmount", (iteration % 5) * 0.25f } });
				phase.arrive_and_wait();
			}
		});
		std::jthread enabledWriter([&] {
			for (int iteration = 0; iteration < Iterations; ++iteration) {
				phase.arrive_and_wait();
				feature.SetPerformanceCostMeasurementEnabled(true);
				phase.arrive_and_wait();
			}
		});
		bool preserved = true;
		for (int iteration = 0; iteration < Iterations; ++iteration) {
			feature.SetSettings({});
			phase.arrive_and_wait();
			phase.arrive_and_wait();
			const auto settings = feature.GetSettings();
			preserved &= settings.Range == 2048 + iteration && settings.Enabled && feature.requestedEnabled.load(std::memory_order_acquire) &&
			             settings.SurfaceNormals == (iteration % 2 != 0) && settings.Curvature == iteration % 3 &&
			             settings.SmoothingRadius == 128 * (1 + iteration % 4) && settings.SmoothingAmount == (iteration % 5) * 0.25f;
		}
		rangeWriter.join();
		enabledWriter.join();
		Require(preserved, "Concurrent partial edits and performance toggles must preserve both requested fields");

		const auto before = feature.GetSettings();
		bool rejected = false;
		try {
			feature.ApplySettingsPatch({ { "Enabled", false }, { "Range", -1 } });
		} catch (const std::invalid_argument&) {
			rejected = true;
		}
		Require(rejected && feature.GetSettings() == before && feature.requestedEnabled.load(),
			"Rejected patches must preserve the requested snapshot and loader admission atomically");
		rejected = false;
		try {
			feature.ApplySettingsPatch({ { "SurfaceNormals", !before.SurfaceNormals }, { "Curvature", 1 }, { "SmoothingRadius", 513 } });
		} catch (const std::invalid_argument&) {
			rejected = true;
		}
		Require(rejected && feature.GetSettings() == before, "Invalid broad-smoothing settings must not partly publish other surface controls");
		std::puts("Terrain tessellation concurrent settings publication passed");
		return 0;
	} catch (const std::exception& error) {
		std::fprintf(stderr, "%s\n", error.what());
		return 1;
	}
}
