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
	" (If this change starts shader compilation while Terrain Tessellation is enabled, wait until its status shows Ready again before continuing gameplay.)"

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
														 { "material", "Materials", "Compare material displacement with pixel parallax.", "Material height, detail and automatic cost selection", true, true, "Choose material depth" },
													 });
	MenuUI::SectionPanelScope sectionPanels;
	const auto recovery = GetRecoveryStatus();
	if (recovery.retryAvailable || recovery.retryPending) {
		auto disabled = Util::DisableGuard(recovery.retryPending || recovery.restartRequired);
		if (ImGui::Button("Retry Terrain Tessellation") && RequestRetry())
			PerformanceTuningRenderer::NotifyFeatureSettingsChanged(this);
		Util::AddTooltip("Rebuilds terrain, decal resources and smoothing shaders without changing your settings. Waits for loading and shader compilation to finish. Native terrain remains active if the retry fails.");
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
		Util::AddTooltip("Fixed uses the chosen smoothing subdivision amount. Adaptive varies smoothing detail to match the Detail Error Target. Material detail is allocated separately. Both can be changed while playing.");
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
		}
		{
			auto disabled = Util::DisableGuard(settings.Mode != AdaptiveMode && !settings.MaterialDisplacement);
			changed |= Util::Widgets::SliderFloat("Detail Error Target", &settings.AdaptiveErrorPixels, MinimumErrorPixels, MaximumErrorPixels, "%.3f px", ImGuiSliderFlags_AlwaysClamp);
			Util::AddTooltip("Lower values request finer adaptive smoothing and material detail. Material detail uses this target with either smoothing method. Both VR eyes use the same terrain geometry.");
		}
		changed |= Util::Widgets::Checkbox("Reuse Patch Surface", &settings.ReusePatchSurface);
		Util::AddTooltip("Experimental: reuses smoothing calculations across generated vertices. Keeps terrain shape, surface normals and motion history consistent. Savings depend on subdivision density and GPU; disable to compare the original path." TERRAIN_TESSELLATION_COMPILATION_NOTICE);
		MenuUI::SectionHeading("Shadow detail");
		changed |= Util::Widgets::Checkbox("Separate Shadow Detail", &settings.SeparateShadowDetail);
		Util::AddTooltip("Caps subdivisions in terrain shadow maps, including following decals. Camera colour, depth and shadow-mask passes keep their normal detail. Lower budgets can change shadow silhouettes and self-shadowing.");
		{
			auto disabled = Util::DisableGuard(!settings.SeparateShadowDetail);
			int factor = static_cast<int>(settings.ShadowMaxFactor);
			if (Util::Widgets::SliderInt("Shadow Maximum Subdivision", &factor, int(MinimumFactor), int(MaximumFactor), "%d", ImGuiSliderFlags_AlwaysClamp)) {
				settings.ShadowMaxFactor = static_cast<uint32_t>(factor);
				changed = true;
			}
			Util::AddTooltip("Maximum shadow-map subdivisions for smoothing and displaced materials. This caps the configured limits; 1 uses the native patch density. Quantized material detail can differ at non-power-of-two caps. Heights and material texture mips remain the same as visible terrain.");
		}
		MenuUI::SectionHeading("Patch culling");
		changed |= Util::Widgets::Checkbox("Patch Culling", &settings.PatchCulling);
		Util::AddTooltip("Skips terrain subdivision outside the current view. Conservatively includes displaced terrain and either VR eye. Disable to compare its GPU cost." TERRAIN_TESSELLATION_COMPILATION_NOTICE);
		if (!settings.PatchCulling)
			MenuUI::AvailabilityNotice("Enable Patch Culling to use its automatic and aggressive options.");
		const auto cullingDisabled = Util::DisableGuard(!settings.PatchCulling);
		changed |= Util::Widgets::Checkbox("Automatic Patch Culling", &settings.AutomaticCulling);
		Util::AddTooltip("Selects patch culling when enough of a chunk is outside the cached view to justify its subdivision cost. Variable subdivision requires whole-chunk rejection unless fixed smoothing determines the workload. Disable this while Patch Culling is enabled to force culling for comparison; disable Patch Culling for the off baseline." TERRAIN_TESSELLATION_COMPILATION_NOTICE);
		changed |= Util::Widgets::Checkbox("Aggressive Patch Culling", &settings.AggressiveCulling);
		Util::AddTooltip("Experimental: rejects patches against the full frustum and culls each VR eye separately. Disable to compare the conservative side-plane mode that retains both eyes together. Patch Culling must be enabled. Disable Automatic Patch Culling to test all aggressive rejection opportunities." TERRAIN_TESSELLATION_COMPILATION_NOTICE);
	} else if (page.Is("surface")) {
		MenuUI::SectionHeading("Surface shape");
		changed |= Util::Widgets::SliderFloat("Smoothing Strength", &settings.Strength, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		Util::AddTooltip("Blends from native terrain height at 0 to the smooth surface at 1. Terrain collision is unchanged.");
		changed |= Util::Widgets::SliderFloat("Curvature", &settings.Curvature, 0.0f, MaximumCurvature, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		Util::AddTooltip("Scales interpolation tangents before the rise limiter. 0 gives horizontal tangents at original terrain vertices, 1 retains the original interpolation, and 2 doubles tangent slopes before limiting. Subdivision density is controlled on the Quality page.");
		changed |= Util::Widgets::SliderFloat("Maximum Rise", &settings.RiseLimit, 0.0f, MaximumRiseLimit, "%.1f units", ImGuiSliderFlags_AlwaysClamp);
		Util::AddTooltip("Limits interpolation rise around the sampled terrain heights. Broad smoothing can also move those heights; this limit does not cap its displacement.");
		MenuUI::SectionHeading("Broad smoothing");
		changed |= Util::Widgets::SliderFloat("Broad Smoothing Amount", &settings.SmoothingAmount, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		Util::AddTooltip("Blends terrain heights toward a broader smoothed shape. 0 disables this smoothing; 1 applies its full effect, limited to 128 units at the sampled vertices. Terrain collision is unchanged.");
		changed |= Util::Widgets::SliderFloat("Broad Smoothing Radius", &settings.SmoothingRadius, 0.0f, MaximumSmoothingRadius, "%.0f units", ImGuiSliderFlags_AlwaysClamp);
		Util::AddTooltip("Neighbourhood radius used to smooth terrain heights. 0 disables broad smoothing. This controls the size of terrain features being smoothed; the Coverage page controls how far tessellation extends around the player.");
		MenuUI::SectionHeading("Surface lighting");
		changed |= Util::Widgets::Checkbox("Surface Normals", &settings.SurfaceNormals);
		Util::AddTooltip("Derives lighting normals from the smoothed terrain while retaining terrain normal maps. Material displacement keeps the authored material normals. Blends to native lighting at coverage borders. Changes shading without changing geometry.");
	} else if (page.Is("material")) {
		MenuUI::SectionHeading("Material displacement", "Experimental. Requires Extended Materials with parallax or legacy terrain enabled and a nonzero parallax strength.");
		changed |= Util::Widgets::Checkbox("Material Displacement", &settings.MaterialDisplacement);
		Util::AddTooltip("Moves terrain using existing material height maps and replaces pixel parallax in fully covered areas. Requires Extended Materials. Terrain Variation is retained. Collision stays native; displacement is limited to 32 units. Disable for the original pixel-parallax baseline." TERRAIN_TESSELLATION_COMPILATION_NOTICE);
		if (!settings.MaterialDisplacement)
			MenuUI::AvailabilityNotice("Enable Material Displacement to adjust its automatic selection, aggressive mode and subdivision.");
		const auto materialDisabled = Util::DisableGuard(!settings.MaterialDisplacement);
		changed |= Util::Widgets::Checkbox("Automatic Material Displacement", &settings.AutomaticMaterialDisplacement);
		Util::AddTooltip("Adjusts the material subdivision cap between 4 and the configured maximum using projected coverage and estimated camera/shadow work, with hysteresis. Ground and following decals retain the same displacement strength and height-map samples when the view changes. Smoothing may require higher detail. This heuristic does not guarantee GPU savings. Disable to retain the configured cap." TERRAIN_TESSELLATION_COMPILATION_NOTICE);
		changed |= Util::Widgets::Checkbox("Aggressive Material Displacement", &settings.AggressiveMaterialDisplacement);
		Util::AddTooltip("Removes residual pixel parallax, parallax self-shadow and pixel height blending on supported chunks. Uses the same geometry as conservative mode, trading fine material detail for speed. Material Displacement must be enabled.");
		int materialFactor = static_cast<int>(settings.MaterialFactor);
		if (Util::Widgets::SliderInt("Material Subdivision", &materialFactor, int(MinimumMaterialFactor), int(MaximumFactor), "%d", ImGuiSliderFlags_AlwaysClamp)) {
			settings.MaterialFactor = static_cast<uint32_t>(materialFactor);
			changed = true;
		}
		Util::AddTooltip("Maximum detail for displaced materials. Inactive layers, fades and distant terrain use fewer subdivisions. The Detail Error Target on the Quality page controls projected material detail in both smoothing modes. Smoothing can still require higher detail. Compare 4, 8 and 16 in the same view.");
	} else if (page.Is("coverage")) {
		MenuUI::SectionHeading("Smoothing coverage");
		changed |= Util::Widgets::SliderFloat("Tessellation Range", &settings.Range, 0.0f, MaximumRange, "%.0f units", ImGuiSliderFlags_AlwaysClamp);
		Util::AddTooltip("Horizontal distance around the player. 0 applies smoothing throughout loaded full-detail terrain. Distant terrain LOD remains unchanged. Decal handling controls how live decals affect coverage.");
		{
			auto disabled = Util::DisableGuard(settings.Range == 0);
			changed |= Util::Widgets::SliderFloat("Boundary Fade", &settings.FadeFraction, MinimumFadeFraction, 1.0f, "%.3f", ImGuiSliderFlags_AlwaysClamp);
			Util::AddTooltip("Fraction of the smoothing range used for the outer transition to native terrain. A wider fade makes the change more gradual.");
		}
		MenuUI::SectionHeading("Decals");
		int decalMode = static_cast<int>(settings.DecalMode);
		if (Util::Widgets::Combo("Decal Handling", &decalMode, "Protect whole chunk\0Protect decal footprint\0Follow terrain\0")) {
			settings.DecalMode = static_cast<uint32_t>(decalMode);
			changed = true;
		}
		Util::AddTooltip("Protect whole chunk preserves the original safety behavior. Protect decal footprint keeps the ground native around each decal with a smooth transition. Follow terrain projects supported decals onto the same tessellated patches as the ground; unsupported decals or decals with unknown source history retain footprint protection. Unknown coverage retains the whole native chunk. Follow terrain adds GPU work for supported decals. These modes are alternatives; changes take effect at a frame boundary." TERRAIN_TESSELLATION_COMPILATION_NOTICE);
		MenuUI::SectionHeading("Shared borders");
		changed |= Util::Widgets::Checkbox("Shared Chunk Borders", &settings.SharedBorders);
		Util::AddTooltip("Experimental A/B control. Removes internal border fades when all four chunks of a landscape cell are compatible and their shader passes are ready. Decals, material displacement, missing neighbours or unready passes retain protected borders. Uses cached CPU preparation and can increase visible subdivision work. Distant LOD and collision remain unchanged." TERRAIN_TESSELLATION_COMPILATION_NOTICE);
#ifdef DEVBENCH_BRIDGE_ENABLED
		const auto coverage = GetDecalDiagnostics();
		MenuUI::SectionHeading("Decal coverage (developer build)");
		ImGui::Text("Prepared shared-border cells: %u", GetSharedBorderCells());
		ImGui::Text("Following decals: %u", coverage.following);
		ImGui::Text("Footprint fallback associations: %u", coverage.footprints);
		ImGui::Text("Whole-chunk fallbacks: %u", coverage.chunks);
		Util::AddTooltip("Last completed render frame. Following counts successfully drawn decals once; footprints count decal-to-chunk associations; whole-chunk fallback counts chunks. Reasons include requested protection modes and failed admission checks. No GPU readback; these diagnostics are absent from production builds.");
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
