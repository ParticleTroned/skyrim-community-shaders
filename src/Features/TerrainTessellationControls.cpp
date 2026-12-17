#include "TerrainTessellation.h"

#include "Menu/PerformanceTuningRenderer.h"
#include "Menu/SettingsPage.h"
#include "Utils/UI.h"
#ifdef DEVBENCH_BRIDGE_ENABLED
#	include "Menu.h"
#	include "Menu/SettingsActions.h"
#endif

#include <bit>

#define TERRAIN_TESSELLATION_COMPILATION_NOTICE \
	"\n\nMay compile shaders while Terrain Tessellation is enabled."

void TerrainTessellation::DrawSettingsEnabledControl()
{
	auto settings = GetSettings();
	if (Util::Widgets::Checkbox("Enabled", &settings.Enabled))
		ApplySettingsPatch({ { "Enabled", settings.Enabled } });
	Util::AddTooltip("Enables terrain smoothing and optional material displacement." TERRAIN_TESSELLATION_COMPILATION_NOTICE);
}

void TerrainTessellation::DrawSettings()
{
	using namespace TerrainTessellationPolicy;
	MenuUI::SettingsPage page("TerrainTessellation", {
														 { "quality", "Quality", "Choose fixed or adaptive smoothing and its detail.", "Terrain shape and subdivision", true, true, "Smooth terrain" },
														 { "surface", "Surface", "Adjust terrain shape and surface lighting.", "Curvature, broad smoothing and normals", true, true, "Shape the surface" },
														 { "coverage", "Coverage", "Choose the smoothing range and how live decals follow the terrain.", "Range, transitions and decals", true, true, "Set the smoothing area" },
														 { "material", "Materials", "Add depth to terrain textures.", "Material bumps, detail and performance", true, true, "Choose material depth" },
													 });
	MenuUI::SectionPanelScope sectionPanels;
	const auto recovery = GetRecoveryStatus();
	if (recovery.retryAvailable || recovery.retryPending) {
		auto disabled = Util::DisableGuard(recovery.retryPending || recovery.restartRequired);
		if (ImGui::Button("Retry Terrain Tessellation") && RequestRetry())
			PerformanceTuningRenderer::NotifyFeatureSettingsChanged(this);
		Util::AddTooltip("Retries terrain smoothing without changing your settings. May compile shaders; original terrain remains visible until ready.");
	}
	if (recovery.restartRequired)
		MenuUI::AvailabilityNotice("Restart the game before retrying Terrain Tessellation.");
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
		Util::AddTooltip("Fixed uses the chosen smoothing detail. Adaptive varies it to meet the Detail Error Target.");
		{
			auto disabled = Util::DisableGuard(settings.Mode != FixedMode);
			int factor = static_cast<int>(settings.FixedFactor);
			if (Util::Widgets::SliderInt("Fixed Subdivision", &factor, static_cast<int>(MinimumFactor), static_cast<int>(MaximumFactor), "%d", ImGuiSliderFlags_AlwaysClamp)) {
				settings.FixedFactor = static_cast<uint32_t>(factor);
				changed = true;
			}
			Util::AddTooltip("Higher values make terrain smoother but increase GPU cost.");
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
			Util::AddTooltip("Caps adaptive detail. Higher limits allow smoother terrain at a higher GPU cost.");
		}
		{
			auto disabled = Util::DisableGuard(settings.Mode != AdaptiveMode && !settings.MaterialDisplacement);
			changed |= Util::Widgets::SliderFloat("Detail Error Target", &settings.AdaptiveErrorPixels, MinimumErrorPixels, MaximumErrorPixels, "%.3f px", ImGuiSliderFlags_AlwaysClamp);
			Util::AddTooltip("Lower values add finer terrain and material detail at a higher GPU cost.");
		}
		changed |= Util::Widgets::Checkbox("Reuse Patch Surface", &settings.ReusePatchSurface);
		Util::AddTooltip("Reuses smoothing work to help reduce GPU cost without changing terrain shape." TERRAIN_TESSELLATION_COMPILATION_NOTICE);
		MenuUI::SectionHeading("Shadow detail");
		changed |= Util::Widgets::Checkbox("Separate Shadow Detail", &settings.SeparateShadowDetail);
		Util::AddTooltip("Allows lower terrain detail in shadows to reduce GPU cost. Visible terrain keeps its normal detail.");
		{
			auto disabled = Util::DisableGuard(!settings.SeparateShadowDetail);
			int factor = static_cast<int>(settings.ShadowMaxFactor);
			if (Util::Widgets::SliderInt("Shadow Maximum Subdivision", &factor, int(MinimumFactor), int(MaximumFactor), "%d", ImGuiSliderFlags_AlwaysClamp)) {
				settings.ShadowMaxFactor = static_cast<uint32_t>(factor);
				changed = true;
			}
			Util::AddTooltip("Lower values reduce GPU cost but can make terrain shadows less accurate.");
		}
		MenuUI::SectionHeading("Patch culling");
		changed |= Util::Widgets::Checkbox("Patch Culling", &settings.PatchCulling);
		Util::AddTooltip("Skips offscreen terrain detail to reduce GPU work." TERRAIN_TESSELLATION_COMPILATION_NOTICE);
		if (!settings.PatchCulling)
			MenuUI::AvailabilityNotice("Enable Patch Culling to use its automatic and aggressive options.");
		const auto cullingDisabled = Util::DisableGuard(!settings.PatchCulling);
		changed |= Util::Widgets::Checkbox("Automatic Patch Culling", &settings.AutomaticCulling);
		Util::AddTooltip("Uses patch culling where it is likely to improve performance. Off always uses culling where supported." TERRAIN_TESSELLATION_COMPILATION_NOTICE);
		changed |= Util::Widgets::Checkbox("Aggressive Patch Culling", &settings.AggressiveCulling);
		Util::AddTooltip("Skips more offscreen terrain for potential performance gains. In VR, checks visibility separately for each eye." TERRAIN_TESSELLATION_COMPILATION_NOTICE);
	} else if (page.Is("surface")) {
		MenuUI::SectionHeading("Surface shape");
		changed |= Util::Widgets::SliderFloat("Smoothing Strength", &settings.Strength, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		Util::AddTooltip("Higher values smooth the terrain more. 0 disables smoothing but keeps material displacement. Collision is unchanged.");
		changed |= Util::Widgets::SliderFloat("Curvature", &settings.Curvature, 0.0f, MaximumCurvature, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		Util::AddTooltip("Controls slopes where terrain sections meet. 0 flattens these joins; higher values allow steeper slopes at the joins.");
		changed |= Util::Widgets::SliderFloat("Maximum Rise", &settings.RiseLimit, 0.0f, MaximumRiseLimit, "%.1f units", ImGuiSliderFlags_AlwaysClamp);
		Util::AddTooltip("Limits extra bumps and dips added by smoothing. Does not limit Broad Smoothing.");
		MenuUI::SectionHeading("Broad smoothing");
		changed |= Util::Widgets::SliderFloat("Broad Smoothing Amount", &settings.SmoothingAmount, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		Util::AddTooltip("Softens larger terrain bumps. Higher values have a stronger effect; 0 disables it. Collision is unchanged.");
		changed |= Util::Widgets::SliderFloat("Broad Smoothing Radius", &settings.SmoothingRadius, 0.0f, MaximumSmoothingRadius, "%.0f units", ImGuiSliderFlags_AlwaysClamp);
		Util::AddTooltip("Larger values soften broader terrain features. 0 disables Broad Smoothing.");
		MenuUI::SectionHeading("Surface lighting");
		changed |= Util::Widgets::Checkbox("Surface Normals", &settings.SurfaceNormals);
		Util::AddTooltip("Makes terrain lighting follow the smoothed surface.");
	} else if (page.Is("material")) {
		MenuUI::SectionHeading("Material displacement", "Requires Extended Materials with Parallax or Legacy Terrain enabled and Parallax Strength above 0.");
		changed |= Util::Widgets::Checkbox("Material Displacement", &settings.MaterialDisplacement);
		Util::AddTooltip("Adds bumps and dips from terrain textures. Can increase GPU cost. Collision is unchanged." TERRAIN_TESSELLATION_COMPILATION_NOTICE);
		if (!settings.MaterialDisplacement)
			MenuUI::AvailabilityNotice("Enable Material Displacement to adjust these settings.");
		const auto materialDisabled = Util::DisableGuard(!settings.MaterialDisplacement);
		changed |= Util::Widgets::Checkbox("Automatic Material Displacement", &settings.AutomaticMaterialDisplacement);
		Util::AddTooltip("Automatically lowers material detail where useful to help performance. Keeps bump height unchanged. Off uses the chosen subdivision limit." TERRAIN_TESSELLATION_COMPILATION_NOTICE);
		changed |= Util::Widgets::Checkbox("Aggressive Material Displacement", &settings.AggressiveMaterialDisplacement);
		Util::AddTooltip("Reduces fine texture depth and self-shadowing to improve performance. Terrain shape stays the same.");
		int materialFactor = static_cast<int>(settings.MaterialFactor);
		if (Util::Widgets::SliderInt("Material Subdivision", &materialFactor, int(MinimumMaterialFactor), int(MaximumFactor), "%d", ImGuiSliderFlags_AlwaysClamp)) {
			settings.MaterialFactor = static_cast<uint32_t>(materialFactor);
			changed = true;
		}
		Util::AddTooltip("Caps detail in material bumps. Higher values allow finer shapes at a higher GPU cost. Detail Error Target also affects detail.");
	} else if (page.Is("coverage")) {
		MenuUI::SectionHeading("Smoothing coverage");
		changed |= Util::Widgets::SliderFloat("Tessellation Range", &settings.Range, 0.0f, MaximumRange, "%.0f units", ImGuiSliderFlags_AlwaysClamp);
		Util::AddTooltip("Distance around the player where smoothing and material displacement apply. Larger ranges can increase GPU cost. 0 covers all loaded full-detail terrain.");
		{
			auto disabled = Util::DisableGuard(settings.Range == 0);
			changed |= Util::Widgets::SliderFloat("Boundary Fade", &settings.FadeFraction, MinimumFadeFraction, 1.0f, "%.3f", ImGuiSliderFlags_AlwaysClamp);
			Util::AddTooltip("Higher values make the transition to unsmoothed terrain more gradual.");
		}
		MenuUI::SectionHeading("Decals");
		int decalMode = static_cast<int>(settings.DecalMode);
		if (Util::Widgets::Combo("Decal Handling", &decalMode, "Protect whole chunk\0Protect decal footprint\0Follow terrain\0")) {
			settings.DecalMode = static_cast<uint32_t>(decalMode);
			changed = true;
		}
		Util::AddTooltip("Whole chunk: leaves surrounding terrain unchanged.\nFootprint: leaves ground around decals unchanged; some decals need a larger protected area.\nFollow terrain: moves supported decals with the terrain, at a higher GPU cost." TERRAIN_TESSELLATION_COMPILATION_NOTICE);
		MenuUI::SectionHeading("Shared borders");
		changed |= Util::Widgets::Checkbox("Shared Chunk Borders", &settings.SharedBorders);
		Util::AddTooltip("Keeps smoothing continuous across compatible terrain borders. Requires Material Displacement to be off. Can increase GPU cost." TERRAIN_TESSELLATION_COMPILATION_NOTICE);
#ifdef DEVBENCH_BRIDGE_ENABLED
		const auto coverage = GetDecalDiagnostics();
		MenuUI::SectionHeading("Decal coverage (developer build)");
		ImGui::Text("Prepared shared-border cells: %u", GetSharedBorderCells());
		ImGui::Text("Following decals: %u", coverage.following);
		ImGui::Text("Footprint fallback associations: %u", coverage.footprints);
		ImGui::Text("Whole-chunk fallbacks: %u", coverage.chunks);
		Util::AddTooltip("Counts from the last rendered frame: followed decals, protected decal areas, and unchanged terrain chunks. One decal can affect several chunks.");
		for (size_t reason = 0; reason < coverage.reasons.size(); ++reason)
			if (coverage.reasons[reason])
				ImGui::Text("%s: %u", TerrainTessellationDecals::ReasonNames[reason], coverage.reasons[reason]);
#endif
	}
	if (changed)
		ApplySettingsPatch(Difference(original, settings));
}

#undef TERRAIN_TESSELLATION_COMPILATION_NOTICE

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
	if (operation == "retry" || args.contains("terrainTessellation"))
		if (const auto* reason = MenuUI::GetFeatureMutationBlockReason(this))
			return { { "error", reason }, { "errorCode", "settings_locked" } };
	if (operation == "retry") {
		if (!RequestRetry())
			return { { "error", "Terrain retry is unavailable; inspect retryPending and restartRequired" }, { "errorCode", "retry_unavailable" } };
		PerformanceTuningRenderer::NotifyFeatureSettingsChanged(this);
	}
	if (const auto patch = args.find("terrainTessellation"); patch != args.end()) {
		if (!loaded)
			throw std::invalid_argument("Terrain Tessellation is unavailable");
		if (!patch->is_object() || patch->empty())
			throw std::invalid_argument("terrainTessellation must be a nonempty settings object");
		if (!globals::menu || !globals::menu->PrepareSettingsMutation())
			return { { "error", "Could not preserve the saved settings baseline" }, { "errorCode", "settings_unavailable" } };
		const auto before = GetSettings();
		ApplySettingsPatch(*patch);
		if (GetSettings() != before) {
			PerformanceTuningRenderer::NotifyFeatureSettingsChanged(this);
			globals::menu->RequestSettingsDirtyCheck();
		}
	}
	auto result = GetStatus();
	result["settings"] = GetSettings();
	result["sessionOnly"] = true;
	return result;
}
#endif
