#include "TerrainTessellation.h"

#include "Menu/SettingsPage.h"
#include "Utils/UI.h"

#include <bit>

void TerrainTessellation::DrawSettingsEnabledControl()
{
	auto settings = GetSettings();
	if (Util::Widgets::Checkbox("Enabled", &settings.Enabled))
		ApplySettingsPatch({ { "Enabled", settings.Enabled } });
}

void TerrainTessellation::DrawSettings()
{
	using namespace TerrainTessellationPolicy;
	const auto recovery = GetRecoveryStatus();
	if (recovery.retryAvailable || recovery.retryPending) {
		auto disabled = Util::DisableGuard(recovery.retryPending || recovery.restartRequired);
		if (ImGui::Button("Retry Terrain Tessellation"))
			RequestRetry();
		Util::AddTooltip("Rebuilds cached terrain and smoothing shaders without changing your settings. Waits for loading and shader compilation to finish. Native terrain remains active if the retry fails.");
	}
	if (recovery.restartRequired)
		MenuUI::AvailabilityNotice("Restart the game before retrying Terrain Tessellation.");
	MenuUI::SettingsPage page("TerrainTessellation", {
														 { "quality", "Quality", "Choose fixed or adaptive smoothing and its detail.", "Terrain shape and subdivision", true, true, "Smooth terrain" },
														 { "coverage", "Coverage", "Choose how far smoothing extends around the player.", "Range and boundary transition", true, true, "Set the smoothing area" },
													 });
	auto settings = GetSettings();
	const auto original = settings;
	bool changed = false;
	if (page.Is("quality")) {
		MenuUI::SectionHeading("Tessellation quality");
		int mode = static_cast<int>(settings.Mode);
		if (Util::Widgets::Combo("Method", &mode, "Fixed quads\0Adaptive quads\0")) {
			settings.Mode = static_cast<uint32_t>(mode);
			changed = true;
		}
		Util::AddTooltip("Fixed uses the chosen subdivision amount. Adaptive varies detail to match the shape-error target. Both can be changed while playing.");
		{
			auto disabled = Util::DisableGuard(settings.Mode != FixedMode);
			int factor = static_cast<int>(settings.FixedFactor);
			if (Util::Widgets::SliderInt("Fixed Subdivision", &factor, static_cast<int>(MinimumFactor), static_cast<int>(MaximumFactor), "%d", ImGuiSliderFlags_AlwaysClamp)) {
				settings.FixedFactor = static_cast<uint32_t>(factor);
				changed = true;
			}
			Util::AddTooltip("Subdivisions along each original terrain edge. Higher values improve smoothness and increase GPU work.");
		}
		{
			auto disabled = Util::DisableGuard(settings.Mode != AdaptiveMode);
			int factor = static_cast<int>(std::countr_zero(settings.AdaptiveMaxFactor));
			if (Util::Widgets::Combo("Adaptive Maximum Subdivision", &factor,
					"1\0"
					"2\0"
					"4\0"
					"8\0"
					"16\0")) {
				settings.AdaptiveMaxFactor = 1u << factor;
				changed = true;
			}
			Util::AddTooltip("Limits the detail that adaptive smoothing may request. A low limit can prevent reaching the chosen error target.");
			changed |= Util::Widgets::SliderFloat("Adaptive Shape Error", &settings.AdaptiveErrorPixels, MinimumErrorPixels, MaximumErrorPixels, "%.3f px", ImGuiSliderFlags_AlwaysClamp);
			Util::AddTooltip("Lower values preserve finer terrain shape and request more subdivisions. Both VR eyes use the same terrain geometry.");
		}
		MenuUI::SectionHeading("Surface shape");
		changed |= Util::Widgets::SliderFloat("Smoothing Strength", &settings.Strength, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		Util::AddTooltip("Blends from native terrain height at 0 to the smooth surface at 1. Terrain collision is unchanged.");
		changed |= Util::Widgets::SliderFloat("Maximum Rise", &settings.RiseLimit, 0.0f, MaximumRiseLimit, "%.1f units", ImGuiSliderFlags_AlwaysClamp);
		Util::AddTooltip("Limits how far smoothing may raise terrain around its original vertices. Smaller values reduce the risk of covering nearby objects.");
	} else if (page.Is("coverage")) {
		MenuUI::SectionHeading("Smoothing coverage");
		changed |= Util::Widgets::SliderFloat("Tessellation Range", &settings.Range, 0.0f, MaximumRange, "%.0f units", ImGuiSliderFlags_AlwaysClamp);
		Util::AddTooltip("Horizontal distance around the player. 0 applies smoothing throughout loaded full-detail terrain. Distant terrain LOD remains unchanged. Terrain quads touched by live decals retain their native shape to keep decals on the surface.");
		{
			auto disabled = Util::DisableGuard(settings.Range == 0);
			changed |= Util::Widgets::SliderFloat("Boundary Fade", &settings.FadeFraction, MinimumFadeFraction, 1.0f, "%.3f", ImGuiSliderFlags_AlwaysClamp);
			Util::AddTooltip("Fraction of the smoothing range used for the outer transition to native terrain. A wider fade makes the change more gradual.");
		}
	}
	if (changed)
		ApplySettingsPatch(Difference(original, settings));
}

void TerrainTessellation::LoadSettings(json& settings)
{
	SetSettings(TerrainTessellationPolicy::Parse(settings));
}

void TerrainTessellation::SaveSettings(json& settings)
{
	settings = GetSettings();
}

void TerrainTessellation::RestoreDefaultSettings()
{
	SetSettings({});
}

void TerrainTessellation::ValidateSettingsForSave(const json& settings) const
{
	(void)TerrainTessellationPolicy::Parse(settings);
}

#ifdef DEVBENCH_BRIDGE_ENABLED
json TerrainTessellation::Control(const json& args)
{
	for (const auto& [name, value] : args.items()) {
		(void)value;
		if (name != "action" && name != "contractMajor" && name != "clientId" && name != "commandId" &&
			name != "expectedBuildId" && name != "terrainTessellation" && name != "terrainOperation")
			throw std::invalid_argument("Unknown terrain_tessellation argument: " + name);
	}
	const auto operation = args.value("terrainOperation", std::string("inspect"));
	if (operation != "inspect" && operation != "retry")
		throw std::invalid_argument("terrainOperation must be inspect or retry");
	if (operation == "retry" && args.contains("terrainTessellation"))
		throw std::invalid_argument("Apply terrain settings before requesting a retry");
	if (operation == "retry" && !RequestRetry())
		return { { "error", "Terrain retry is unavailable; inspect retryPending and restartRequired" }, { "errorCode", "retry_unavailable" } };
	if (const auto patch = args.find("terrainTessellation"); patch != args.end()) {
		if (!loaded)
			throw std::invalid_argument("Terrain Tessellation is unavailable");
		if (!patch->is_object() || patch->empty())
			throw std::invalid_argument("terrainTessellation must be a nonempty settings object");
		ApplySettingsPatch(*patch);
	}
	auto result = GetStatus();
	result["settings"] = GetSettings();
	result["sessionOnly"] = true;
	return result;
}
#endif
