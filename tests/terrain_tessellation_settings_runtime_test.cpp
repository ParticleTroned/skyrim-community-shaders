#include "Features/TerrainTessellationSettings.h"

#include <algorithm>
#include <atomic>
#include <barrier>
#include <cstdio>
#include <functional>
#include <mutex>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <utility>

using json = nlohmann::json;

struct TerrainTessellation
{
	using Settings = TerrainTessellationPolicy::Settings;
	Settings GetSettings() const;
	void SetSettings(const Settings& settings);
	void ApplySettingsPatch(const json& patch);
	void SetPerformanceCostMeasurementEnabled(bool enabled);
	void RestorePerformanceToggleState(const json&);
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
	RecoveryStatus GetRecoveryStatus() const { return {}; }
	bool RequestRetry() { return false; }

	mutable std::mutex settingsMutex;
	Settings requested;
	std::atomic_bool requestedEnabled{ false };
};

#include "terrain_tessellation_settings_runtime_under_test.h"

namespace TestUI
{
	std::string_view page = "quality", label;
	json value;
	int disabled = 0;
	std::function<void()> afterEdit;
	template <class T>
	bool Edit(const char* name, T* destination)
	{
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
	bool Button(const char*) { return false; }
}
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
	void AvailabilityNotice(const char*) {}
	void SectionHeading(const char*) {}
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
			TestUI::label = label;
			TestUI::value = input;
			if (TestUI::label == "Enabled")
				feature.DrawSettingsEnabledControl();
			else
				feature.DrawSettings();
			Require(feature.GetSettings() == Parse({ { field, expected } }, before), "A UI control changed the wrong setting or escaped its range");
			Require(TestUI::disabled == 0, "A control leaked its disabled state");
		};
		for (bool enabled : { true, false, true })
			edit("Enabled", enabled, "Enabled", enabled);
		for (int factor = 1; factor <= 16; ++factor)
			edit("Fixed Subdivision", factor, "FixedFactor", factor);
		edit("Fixed Subdivision", -10, "FixedFactor", 1);
		edit("Fixed Subdivision", 100, "FixedFactor", 16);
		edit("Adaptive Maximum Subdivision", 4, "AdaptiveMaxFactor", 8);
		edit("Adaptive Shape Error", 32, "AdaptiveErrorPixels", 4);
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
				 SliderCase{ "quality", "Adaptive Shape Error", "AdaptiveErrorPixels", MinimumErrorPixels, MaximumErrorPixels },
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
		edit("Tessellation Range", 0, "Range", 0);
		edit("Boundary Fade", MinimumFadeFraction, "FadeFraction", 1);
		edit("Tessellation Range", 1024, "Range", 1024);
		edit("Boundary Fade", 0.5f, "FadeFraction", 0.5f);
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
}

int main()
{
	try {
		TestControls();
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
