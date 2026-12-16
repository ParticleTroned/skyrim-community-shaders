#include "Menu/SettingsPage.h"
#include "SnowCover.h"

#include "Menu.h"
#include "SnowCover/Environment.h"
#include "Utils/UI.h"
#include "Wetterness/SnowMelt.h"

namespace
{
	void Slider(const char* label, json& config, const char* key, float minimum, float maximum, const char* format = "%.3f")
	{
		float value = config.at(key);
		if (Util::Widgets::SliderFloat(label, &value, minimum, maximum, format))
			config[key] = value;
	}

	void Flag(const char* label, json& config, const char* key)
	{
		uint value = config.at(key);
		if (Util::Widgets::CheckboxFlags(label, &value, 1u))
			config[key] = value;
	}

	void Toggle(const char* label, json& config, const char* key)
	{
		bool value = config.at(key);
		if (Util::Widgets::Checkbox(label, &value))
			config[key] = value;
	}

	void Tint(const char* label, json& config, const char* key)
	{
		auto value = config.at(key).get<std::array<float, 4>>();
		if (Util::Widgets::ColorEdit4(label, value.data()))
			config[key] = value;
	}

	void Texture(const char* label, json& config, const char* key, bool& editing)
	{
		char value[256]{};
		strncpy_s(value, config.at(key).get_ref<const std::string&>().c_str(), _TRUNCATE);
		if (Util::Widgets::InputText(label, value, sizeof(value)))
			config[key] = value;
		editing |= ImGui::IsItemActive();
	}
}

void SnowCover::DrawSettings()
{
	MenuUI::SettingsPage page("SnowCover", {
											   { "coverage", "Coverage", "Global snow effects, altitude, rooftops and fire melting.", "Global snow coverage and effects", true, true, "Choose coverage" },
											   { "seasons", "Seasons", "Tune seasonal snow and weather globally or for the current region.", "Seasonal snow and weather", true, true, "Tune snow" },
											   { "region", "Region", "Tune foliage and distance globally or regionally. Maps stay regional.", "Coverage and distance" },
											   { "material", "Material", "Tune textures, colour, slopes and sparkle globally or regionally.", "Snow surface appearance" },
										   });
	auto enabledGuard = Util::DisableGuard(!settings.Enable);
	editingTexture = false;
	const SKSE::stl::scope_exit preview([this] { ApplyPendingWorldEdits(); });
	if (page.Is("coverage")) {
		DrawCoverageSettings();
		ValidateSettings();
		return;
	}
	if (!page.Is("seasons") && !page.Is("region") && !page.Is("material"))
		return;
	if (!globals::menu->PrepareSettingsMutation()) {
		MenuUI::PageNotice("Could not preserve the saved settings baseline.", MenuUI::NoticeKind::Error);
		return;
	}
	if (!HasCurrentWorldConfig()) {
		MenuUI::PageNotice("Wait for the current region to load before editing snow settings.");
		return;
	}
	DrawWorldActions();
	ImGui::PushID(lastWorldspace.c_str());
	ImGui::PushID(editGlobal ? "global" : "region");
	const SKSE::stl::scope_exit restoreScope([] {
		ImGui::PopID();
		ImGui::PopID();
	});
	const auto before = worldOverrides.Resolve(worldConfigBase, lastWorldspace, !editGlobal);
	auto config = before;
	if (page.Is("seasons"))
		DrawSeasonSettings(config);
	if (page.Is("region"))
		DrawWorldSettings(config);
	if (page.Is("material"))
		DrawMaterialSettings(config);
	try {
		if (config != before) {
			worldOverrides.Edit(lastWorldspace, editGlobal, before, config);
			worldEditsPending = true;
			status.clear();
			globals::menu->RequestSettingsDirtyCheck();
		}
	} catch (const std::exception& error) {
		worldEditError = error.what();
	}
	ApplyPendingWorldEdits();
	if (!worldEditError.empty())
		MenuUI::PageNotice("Edits are not applied or saved: " + worldEditError, MenuUI::NoticeKind::Error);
}

void SnowCover::DrawCoverageSettings()
{
	MenuUI::SectionPanelScope sectionPanels;
	MenuUI::SectionHeading("Snow effects");
	DrawPerformanceSettings(true);
	MenuUI::SectionHeading("Global snow coverage", "These controls apply in every region where Snow Cover is enabled.");
	Util::Widgets::CheckboxFlags("Snow on movable objects", &settings.AffectHavok, 1u);
	if (auto tooltip = Util::HoverTooltipWrapper())
		ImGui::TextUnformatted("On: loose objects can collect snow. Off: they keep their original appearance. Snow may slide over objects as they tumble; characters are unaffected.");
	Util::Widgets::CheckboxFlags("Tint harvestable plants", &settings.AffectFloraTint, 1u);
	if (auto tooltip = Util::HoverTooltipWrapper())
		ImGui::TextUnformatted("On: harvestable plants change color with the season. Off: their original colors remain. Snow coverage is controlled separately.");
	Util::Widgets::SliderFloat("Global snow altitude offset", &settings.SnowHeightOffset, DEFAULT_WINTER_HEIGHT_OFFSET, DEFAULT_SUMMER_HEIGHT_OFFSET);
	Util::AddTooltip("Higher values keep snow on higher ground; lower values spread it farther downhill. Adjusts the seasonal snow line.");
	Util::Widgets::Checkbox("Survival Mode cold", &survivalEnabled);
	if (auto tooltip = Util::HoverTooltipWrapper())
		ImGui::TextUnformatted("On: Snow Cover can make the area freezing in Survival Mode. Off: the game's usual cold rules apply. Automatic seasonal coverage needs a supported snow map; snowfall-only mode uses accumulated weather snow.");

	MenuUI::SectionHeading("Rooftops");
	Util::Widgets::SliderFloat("Rooftop snow", &settings.RooftopSnow, 0.0f, DEFAULT_SUMMER_HEIGHT_OFFSET, "%.0f");
	if (auto tooltip = Util::HoverTooltipWrapper())
		ImGui::TextUnformatted("Adds more snow to exposed rooftops when automatic snow coverage is enabled. Higher values keep roofs snowy in milder conditions; 0 removes this extra coverage. Snowfall-only mode ignores this addition.");
	{
		Util::DisableGuard disable(!settings.EnableRooftops || settings.RooftopSnow <= 0.0f);
		Util::Widgets::SliderFloat("Rooftop height", &settings.RooftopHeight, 32.0f, 1024.0f, "%.0f");
		Util::AddTooltip("Height above a building's base where full rooftop snow begins. Lower values allow extra snow farther down the building.");
		Util::Widgets::SliderFloat("Rooftop sky exposure", &settings.RooftopExposure, 0.0f, 0.95f);
		Util::AddTooltip("How open to the sky a roof must be to receive extra snow. Higher values restrict it to more exposed roofs.");
	}
	{
		const auto fireMeltDisabled = Util::DisableGuard(!fireMeltSettings.Enabled);
		MenuUI::SectionPanelScope nestedSectionPanels;
		MenuUI::SectionHeading("Fire melting");
		Util::Widgets::SliderFloat("Fire melt radius scale", &fireMeltSettings.RadiusScale, 1.0f, 16.0f, "%.1fx");
		Util::AddTooltip("How far melting spreads around each fire. Higher values clear a wider patch.");
		Util::Widgets::SliderFloat("Fire melt strength", &fireMeltSettings.Strength, 0.0f, 1.0f);
		Util::AddTooltip("How much snow fires remove. 1 fully clears the hottest area; 0 leaves the snow unchanged.");
	}
}

void SnowCover::DrawWorldActions()
{
	MenuUI::SectionPanelScope sectionPanels;
	MenuUI::SectionHeading("Edit scope", "Global edits apply across supported regions. Unedited values follow each region's installed configuration. Current Region edits override global values.");
	if (ImGui::RadioButton("Global", editGlobal))
		editGlobal = true;
	ImGui::SameLine();
	if (ImGui::RadioButton("Current Region", !editGlobal))
		editGlobal = false;
	if (!lastWorldspace.empty())
		ImGui::Text("Current region: %s", lastWorldspace.c_str());
	bool regionalAppearance = false;
	if (const auto region = worldOverrides.regions.find(lastWorldspace); region != worldOverrides.regions.end())
		for (const auto& [key, value] : region->second.items()) {
			(void)value;
			regionalAppearance |= !SnowConfig::IsRegional(key);
		}
	if (editGlobal && regionalAppearance)
		MenuUI::PageNotice("This region has personal overrides. Use Current Region > Use global settings to inherit global appearance edits here.");
	MenuUI::DetailGrid actions("SnowCoverRegionActions", 3, ImGui::GetFontSize() * 12);
	actions.Next();
	if (ImGui::Button("Save Snow Cover", { -FLT_MIN, 0 }))
		SaveConfig();
	Util::AddTooltip("Saves global settings and every edited region together. The feature Save and Save CSX Settings buttons save these edits too.");
	actions.Next();
	if (ImGui::Button(editGlobal ? "Reset global edits" : "Use global settings", { -FLT_MIN, 0 })) {
		if (editGlobal)
			worldOverrides.global = json::object();
		else
			worldOverrides.UseGlobal(lastWorldspace);
		worldEditsPending = true;
		status.clear();
		globals::menu->RequestSettingsDirtyCheck();
	}
	Util::AddTooltip(editGlobal ? "Removes personal global edits. Regions keep their installed settings and personal overrides. Save to retain this change." : "Removes this region's personal season and material overrides. Its map and snow switch are preserved. Save to retain this change.");
	actions.Next();
	if (ImGui::Button("Reload installed config", { -FLT_MIN, 0 }))
		reloadRequested.store(true);
	Util::AddTooltip("Reads the installed region file again, retaining all personal edits. Use the feature Load button to discard unsaved personal edits.");
	if (!status.empty())
		MenuUI::PageNotice(status);
}

void SnowCover::DrawWorldSettings(json& config)
{
	MenuUI::SectionPanelScope sectionPanels;
	MenuUI::SectionHeading(editGlobal ? "Global coverage" : "Regional coverage");
	if (!editGlobal) {
		Toggle("Snow in this region", config, "EnableSnowCover");
		Util::AddTooltip("On: allows Snow Cover in the current region. Off: leaves this region unchanged while other regions keep their own settings.");
	}
	Flag("Seasonal grass tint", config, "AffectGrassTint");
	Util::AddTooltip("On: grass changes color with the season. Off: it keeps its original color. Requires Seasonal foliage tint; snow coverage is separate.");
	Flag("Seasonal tree tint", config, "AffectTreeTint");
	Util::AddTooltip("On: tree foliage changes color with the season. Off: it keeps its original color. Requires Seasonal foliage tint; snow coverage is separate.");
	Slider("Foliage tint altitude bias", config, "FoliageHeightOffset", DEFAULT_WINTER_HEIGHT_OFFSET, DEFAULT_SUMMER_HEIGHT_OFFSET, "%.0f");
	Util::AddTooltip("Moves the autumn-colour transition relative to the seasonal snow line. Lower (more negative) values spread the tint farther downhill; higher values restrict it to higher ground. Zero starts the tint at the seasonal snow line. Requires Seasonal foliage tint and the relevant grass, tree or harvestable-plant tint switch. Changes foliage colour, not snow coverage.");
	Slider("Snowline transition width", config, "BlendSmoothness", 1.0f, 10000.0f, "%.0f units");
	Util::AddTooltip("Height range, in game units, over which seasonal snow builds from no cover to full cover. Lower values make a sharper snow boundary; higher values spread the transition over more elevation. This also changes the altitude range of seasonal foliage tint. It does not change how quickly snow accumulates or melts; use Seasons for those speeds.");
	MenuUI::SectionHeading("Distance falloff");
	Slider("Weather snow fade start", config, "WeatherFadeStart", 0.0f, 200000.0f);
	Util::AddTooltip("Distance where snow added by current weather starts fading. Increase it to keep recent snowfall visible farther away.");
	Slider("Weather snow fade end", config, "WeatherFadeEnd", 1.0f, 300000.0f);
	Util::AddTooltip("Distance where weather-added snow finishes fading. Seasonal mountain snow is controlled separately.");
	Slider("Object snow fade start", config, "ObjectFadeStart", 0.0f, 40000.0f);
	Util::AddTooltip("Distance where snow on objects starts fading. Lower values reduce distant coverage sooner.");
	Slider("Object snow fade end", config, "ObjectFadeEnd", 1.0f, 40001.0f);
	Util::AddTooltip("Distance where object snow reaches the selected fade amount. Increase it to keep full coverage farther away.");
	Slider("Object snow fade amount", config, "ObjectFadeAmount", 0.0f, 1.0f);
	Util::AddTooltip("How much snow fades from objects and their distant models. Defaults to 0, keeping full coverage; 1 removes it fully beyond the fade distance.");
	if (editGlobal)
		return;
	MenuUI::SectionHeading("Snow altitude map", "Map textures and coordinates apply only to this region. Save Snow Cover to retain edits.");
	Texture("Map texture", config, "MapTexture", editingTexture);
	Util::AddTooltip("Snow map supplied for this region. Leave the field to preview the map; Save Snow Cover to retain it.");
	const auto coordinate = [](const char* label, json& value, const char* help) {
		double edited = value.get<double>();
		const bool changed = Util::Widgets::InputDouble(label, &edited, 0, 0, "%.3f");
		Util::AddTooltip(help);
		if (changed)
			value = static_cast<float>(edited);
		return changed;
	};
	const char* firstHelp = "World coordinates of one corner covered by the snow map. Use the coordinates supplied with that map.";
	const char* oppositeHelp = "World coordinates of the opposite corner covered by the snow map. Wrong coordinates place snow in the wrong areas.";
	coordinate("Map first corner X", config["MapMin"][0], firstHelp);
	coordinate("Map first corner Y", config["MapMin"][1], firstHelp);
	coordinate("Map opposite corner X", config["MapMax"][0], oppositeHelp);
	coordinate("Map opposite corner Y", config["MapMax"][1], oppositeHelp);
	Slider("Map altitude scale", config, "MapZscale", 0.1f, 1000000.0f);
	Util::AddTooltip("Strength of the snow map's height differences. Higher values make snowy and snow-free areas differ more strongly.");
}

void SnowCover::DrawSeasonSettings(json& config)
{
	MenuUI::SectionPanelScope sectionPanels;
	MenuUI::SectionHeading("Snow source");
	Toggle("Snow only from snowfall", config, "SnowfallOnly");
	Util::AddTooltip("On: snow builds only during snowfall and melts afterward. Removes automatic mountain and seasonal snow cover. Your weather setup decides when it snows, including summer storms. Existing terrain snow and seasonal foliage colours are unchanged.");
	if (config.at("SnowfallOnly").get<bool>())
		MenuUI::PageNotice("The snow line settings below still control seasonal foliage colours. Weather snow uses the accumulation and melting speeds.");
	MenuUI::SectionHeading("Seasonal snow line");
	int summer = config.at("MaxSummerMonth").get<int>();
	int winter = config.at("MaxWinterMonth").get<int>();
	if (Util::Widgets::SliderInt("Peak summer month (0-11)", &summer, 0, 11))
		config["MaxSummerMonth"] = summer;
	Util::AddTooltip("Month used for peak summer conditions. 0 is Morning Star; 6 is Sun's Height.");
	if (Util::Widgets::SliderInt("Peak winter month (0-11)", &winter, 0, 11))
		config["MaxWinterMonth"] = winter;
	Util::AddTooltip("Month used for peak winter conditions. 0 is Morning Star; 11 is Evening Star.");
	Slider("Summer snow altitude", config, "SummerHeightOffset", DEFAULT_WINTER_HEIGHT_OFFSET, DEFAULT_SUMMER_HEIGHT_OFFSET);
	Util::AddTooltip("Snow line at peak summer. Higher values leave snow only on higher ground; lower values spread it downhill.");
	Slider("Winter snow altitude", config, "WinterHeightOffset", DEFAULT_WINTER_HEIGHT_OFFSET, DEFAULT_SUMMER_HEIGHT_OFFSET);
	Util::AddTooltip("Snow line at peak winter. Lower values bring snow farther downhill; higher values keep lower ground clearer.");
	MenuUI::SectionHeading("Weather snow");
	Slider("Snow accumulation speed", config, "SnowingSpeed", 0.01f, 10.0f);
	Util::AddTooltip("How quickly snowfall builds visible cover as game time passes. Higher values cover the ground sooner.");
	Slider("Snow melting speed", config, "MeltingSpeed", 0.01f, 10.0f);
	Util::AddTooltip("How quickly weather-built snow clears after snowfall ends. Higher values clear it sooner; rain speeds melting up.");
}

void SnowCover::DrawMaterialSettings(json& config)
{
	MenuUI::SectionPanelScope sectionPanels;
	MenuUI::SectionHeading("Snow textures");
	Toggle("Match landscape snow color", config, "UseLandscapeSnowColor");
	Util::AddTooltip("Matches installed main and alternate snow textures, including seasonal swaps, across terrain and snow coatings. Corrects legacy snow colors inside PBR terrain. Keeps configured detail, shine and tints. Missing or unsupported textures keep configured color. Off uses configured color. Save Snow Cover to retain this option.");
	Texture("Main texture", config, "MainTexture", editingTexture);
	Util::AddTooltip("Main snow surface supplied by your texture mod. Enter its path below Data without the .dds ending. Landscape snow color overrides its color when available, while keeping its normal and material maps. Save Snow Cover after changing the path.");
	Texture("Alternative texture", config, "AltTexture", editingTexture);
	Util::AddTooltip("Second snow or ice surface used on different slopes. Enter its path below Data without the .dds ending. Landscape snow color overrides its color when available, while keeping its normal and material maps. Save Snow Cover after changing the path.");
	MenuUI::SectionHeading("Colour and reflections");
	Tint("Main tint", config, "MainTint");
	Util::AddTooltip("Color of the main snow surface. Lower opacity reveals more of the original color and reduces seasonal snow on foliage.");
	Tint("Alternative tint", config, "AltTint");
	Util::AddTooltip("Color of the second snow surface. Lower opacity lets more of the original surface color show through.");
	Slider("Main shine", config, "MainSpec", 0.0f, 1.0f);
	Util::AddTooltip("Brightness of reflections on the main snow surface. Higher values make it shinier.");
	Slider("Alternative shine", config, "AltSpec", 0.0f, 1.0f);
	Util::AddTooltip("Brightness of reflections on the second snow surface. Higher values make it shinier.");
	MenuUI::SectionHeading("Slopes");
	Slider("Minimum slope", config, "MinAngle", 0.0f, 1.0f);
	Util::AddTooltip("How flat a surface must be before snow starts sticking. 0 means a vertical wall; 1 means flat ground. Higher values keep snow off steeper slopes.");
	Slider("Full coverage slope", config, "MaxAngle", 0.0f, 1.0f);
	Util::AddTooltip("How flat a surface must be for full snow coverage. 0 means a vertical wall; 1 means flat ground. Higher values reserve full coverage for flatter ground.");
	Slider("Main material peak slope", config, "PeakMainAngle", 0.0f, 1.0f);
	Util::AddTooltip("Slope where the main snow texture is preferred. Lower values favor steep surfaces; higher values favor flat ground.");
	Slider("Alternative material peak slope", config, "PeakAltAngle", 0.0f, 1.0f);
	Util::AddTooltip("Slope where the second snow texture is preferred. Lower values favor steep surfaces; higher values favor flat ground.");
	MenuUI::SectionHeading("Surface detail");
	Slider("Texture scale", config, "UVScale", 0.01f, 10.0f);
	Util::AddTooltip("Size of repeating snow detail. Higher values repeat it more often, making the visible pattern smaller.");
	Slider("Sparkle smoothing", config, "ScreenSpaceScale", 1.0f, 3.0f);
	Util::AddTooltip("Smooths very fine sparkle detail. Higher values blend small flashes together more strongly.");
	Slider("Sparkle density", config, "LogMicrofacetDensity", 0.0f, 40.0f);
	Util::AddTooltip("How densely tiny reflections cover the snow. Higher values produce finer, denser sparkle; lower values leave more isolated flashes.");
	Slider("Sparkle softness", config, "MicrofacetRoughness", 0.001f, 1.0f);
	Util::AddTooltip("How widely snow reflects sparkle light. Higher values soften and broaden the highlights.");
	Slider("Sparkle variation", config, "DensityRandomization", 0.001f, 5.0f);
	Util::AddTooltip("How unevenly sparkles are distributed. Higher values give more variation between patches of snow.");
}

void SnowCover::DrawPerformanceSettings(bool advanced)
{
	Util::Widgets::CheckboxFlags("Detailed foliage snow", &settings.EnableExpensiveFoliage, 1u);
	Util::AddTooltip("On: snow follows leaf and grass edges more closely. Off: uses simpler coverage that costs less to draw.");
	Util::Widgets::CheckboxFlags("Snow glints", &settings.EnableGlints, 1u);
	Util::AddTooltip("On: compatible snow surfaces sparkle in the light. Off: keeps ordinary snow reflections without the extra sparkle work.");
	Util::Widgets::CheckboxFlags("Rooftop coverage", &settings.EnableRooftops, 1u);
	Util::AddTooltip("On: exposed roofs can collect extra snow. Off: roofs follow the same snow line as other surfaces.");
	Util::Widgets::CheckboxFlags("Seasonal foliage tint", &settings.EnableFoliageTint, 1u);
	Util::AddTooltip("On: grass and plants can change color with the season. Off: keeps their original colors. Snow coverage is unaffected.");
	if (Util::Widgets::Checkbox("Snowmelt wetness", &meltWetnessEnabled))
		WetternessSnowMelt::Reset();
	Util::AddTooltip("Leaves local wet surfaces and puddles as snow melts, including around fires. Uses Wetterness drying controls and requires Wetterness to be enabled.");
	Util::Widgets::Checkbox("Melt snow near fires", &fireMeltSettings.Enabled);
	if (auto tooltip = Util::HoverTooltipWrapper())
		ImGui::TextUnformatted("On: nearby fires clear patches of snow. Off: fires leave snow untouched. Applies to placed fires, not spells or projectiles.");
	if (advanced) {
		Util::Widgets::CheckboxFlags("Skip objects outside snowy areas", &settings.EnableBoundsCulling, 1u);
		Util::AddTooltip("On: skips snow processing for objects that cannot receive snow. Off: checks them anyway. Normally the picture should stay the same.");
	}
}
