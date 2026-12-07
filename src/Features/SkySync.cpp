#include "SkySync.h"
#include "AdaptiveBrightness.h"
#include "Menu/SettingsPage.h"
#include "RE/S/Setting.h"
#include "SkySyncSettings.h"
#include "Utils/UI.h"
#include <bit>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

#include "Utils/Finite.h"

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	SkySync::Settings,
	Enabled,
	UseAlternateSunPath,
	EnableSunLensFlare,
	MoonLightSource,
	SunPath,
	CustomAngle,
	SunriseBeginOffset,
	SunriseEndOffset,
	SunsetBeginOffset,
	SunsetEndOffset,
	MinShadowElevation,
	DimSunlightUnderHorizon,
	HorizonFadeHours,
	HorizonFadeElevation,
	HorizonElevation,
	ShadowTransitionDuration,
	DimVolumetricLighting,
	NewMoonIntensity,
	CrescentMoonIntensity,
	FullMoonIntensity)

void SkySync::DrawSettings()
{
	MenuUI::SettingsPage page("SkySync", {
											 { "path", "Sky path", "Choose how the sun and moon move and light the scene.", "Sun and moon trajectories", true, true, "Choose movement and light" },
											 { "lighting", "Lighting", "Refine horizon lighting and shadow length.", "Horizon fading and shadows", true, true, nullptr },
											 { "timing", "Timing", "Adjust the visible sunrise and sunset.", "Sunrise and sunset offsets", true, true, "Refine time transitions" },
											 { "worldspaces", "Worldspaces", "Leave selected realms to the game's own lighting.", "Worldspace exclusions", true, true, nullptr },
										 });

	if (page.Is("path")) {
		Util::Widgets::Checkbox("Use alternate sun path", &settings.UseAlternateSunPath);
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::TextUnformatted("Calculate sun position based on time of day and season instead of vanilla movement.");
		}

		Util::Widgets::Checkbox("Enable weather lens flare", &settings.EnableSunLensFlare);
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::TextUnformatted("Shows the bright glow and streaks around the sun supplied by the current weather. Off hides them. Some weather has no flare.");
		}

		if (settings.UseAlternateSunPath) {
			if (Util::Widgets::Combo("Sun path", &settings.SunPath, SunPathNames, static_cast<int>(SunPath::Count)))
				SetSunAngle();
			if (auto _tt = Util::HoverTooltipWrapper()) {
				ImGui::TextUnformatted("Choose the trajectory the sun takes across the sky.");
			}

			if (settings.SunPath == static_cast<int32_t>(SunPath::Custom)) {
				if (Util::Widgets::SliderFloat("Custom angle", &settings.CustomAngle, -90.0f, 90.0f, "%.0f", ImGuiSliderFlags_AlwaysClamp))
					SetSunAngle();
				if (auto _tt = Util::HoverTooltipWrapper()) {
					ImGui::TextUnformatted("Set a custom angle for the sun's trajectory.");
				}
			}
		}

		Util::Widgets::Combo("Moon light source", &settings.MoonLightSource, MoonLightSourceNames, static_cast<int>(MoonLightSource::Count));
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::TextUnformatted("Select which moon casts shadows during the night.");
		}
	}
	if (page.Is("lighting")) {
		Util::Widgets::SliderFloat("Min Shadow Elevation", &settings.MinShadowElevation, 0.0f, MaxShadowElevation, "%.1f deg", ImGuiSliderFlags_AlwaysClamp);
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::Text("The minimum angle sunlight will set to. Caps shadow length. Higher = shorter shadows at sunset/sunrise.");
		}
		bool dimSunlight = settings.DimSunlightUnderHorizon;
		float fadeHours = settings.HorizonFadeHours;
		bool dimmingChanged = Util::Widgets::Checkbox("Dim Sunlight Under Horizon", &dimSunlight);
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::TextUnformatted("Fade direct light by elevation, then bring in moonlight using night weather colours. Lightning stays visible.");
		if (dimSunlight || settings.DimVolumetricLighting)
			dimmingChanged |= Util::Widgets::SliderFloat("Moonlight Fade Duration", &fadeHours, 0.0f, MaxHorizonFadeHours, "%.1f h", ImGuiSliderFlags_AlwaysClamp);
		if (dimmingChanged)
			SetSunlightDimming(dimSunlight, fadeHours);
		Util::Widgets::SliderFloat("Horizon elevation", &settings.HorizonElevation, MinHorizonElevation, 0.0f, "%.1f deg", ImGuiSliderFlags_AlwaysClamp);
		Util::AddTooltip("The effective horizon for sun and moon lighting. Negative values let light persist below the geometric horizon.");
		Util::Widgets::SliderFloat("Horizon fade elevation", &settings.HorizonFadeElevation, 0.0f, MaxHorizonFadeElevation, "%.1f deg", ImGuiSliderFlags_AlwaysClamp);
		Util::AddTooltip("Angular distance over which light reaches full strength above the effective horizon.");
		Util::Widgets::SliderFloat("Shadow transition duration", &settings.ShadowTransitionDuration, 0.0f, 600.0f, "%.0f game seconds", ImGuiSliderFlags_AlwaysClamp);
		Util::Widgets::Checkbox("Dim volumetric lighting", &settings.DimVolumetricLighting);
		Util::Widgets::SliderFloat("New moon intensity", &settings.NewMoonIntensity, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		Util::Widgets::SliderFloat("Crescent moon intensity", &settings.CrescentMoonIntensity, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		Util::Widgets::SliderFloat("Full moon intensity", &settings.FullMoonIntensity, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
	}
	if (page.Is("worldspaces"))
		DrawWorldspaceSettings();
	if (page.Is("timing")) {
		MenuUI::SectionHeading("Sunrise and sunset", "Moves the sun path and its lighting handover. Moonlight follows the effective horizon.");
		Util::Widgets::SliderFloat("Sunrise Begin (Hours)", &settings.SunriseBeginOffset, -5.0f, 5.0f, "%.1f", ImGuiSliderFlags_AlwaysClamp);
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::TextUnformatted("Offset for when the sun starts rising.");
		}
		Util::Widgets::SliderFloat("Sunrise End (Hours)", &settings.SunriseEndOffset, -5.0f, 5.0f, "%.1f", ImGuiSliderFlags_AlwaysClamp);
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::TextUnformatted("Offset for when the sun finishes rising.");
		}
		Util::Widgets::SliderFloat("Sunset Begin (Hours)", &settings.SunsetBeginOffset, -5.0f, 5.0f, "%.1f", ImGuiSliderFlags_AlwaysClamp);
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::TextUnformatted("Offset for when the sun starts setting.");
		}
		Util::Widgets::SliderFloat("Sunset End (Hours)", &settings.SunsetEndOffset, -5.0f, 5.0f, "%.1f", ImGuiSliderFlags_AlwaysClamp);
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::TextUnformatted("Offset for when the sun finishes setting.");
		}
	}
}

void SkySync::DrawWorldspaceSettings()
{
	static std::array<char, MaxWorldspaceEditorIDLength + 1> editorID{};
	static bool invalidList = false;
	auto addWorldspace = [&](const char* a_editorID) {
		auto worldspaces = settings.DisabledWorldspaces;
		if (std::ranges::none_of(worldspaces, [&](const auto& entry) { return _stricmp(entry.c_str(), a_editorID) == 0; }))
			worldspaces.emplace_back(a_editorID);
		invalidList = !SetDisabledWorldspaces(worldspaces);
		if (!invalidList)
			editorID.fill('\0');
	};
	Util::Widgets::InputText("Worldspace Editor ID", editorID.data(), editorID.size());
	Util::AddTooltip("Sky Sync leaves lighting and weather lens flares to the game in these worldspaces. Changes take effect on the next sky update.");
	if (ImGui::Button("Add worldspace"))
		addWorldspace(editorID.data());
	if (const auto worldspace = GetCurrentWorldspace()) {
		if (const char* currentID = worldspace->GetFormEditorID(); currentID && *currentID) {
			ImGui::Text("Current worldspace: %s", currentID);
			if (ImGui::Button("Add current worldspace"))
				addWorldspace(currentID);
		}
	}
	if (invalidList)
		ImGui::TextWrapped("List unchanged. Use at most %zu entries, each with 1-%zu bytes and no control characters.", MaxDisabledWorldspaces, MaxWorldspaceEditorIDLength);

	std::optional<size_t> removeIndex;
	if (ImGui::BeginTable("DisabledWorldspaces", 2, ImGuiTableFlags_SizingStretchProp)) {
		const SKSE::stl::scope_exit endTable([] { ImGui::EndTable(); });
		for (size_t i = 0; i < settings.DisabledWorldspaces.size(); ++i) {
			ImGui::PushID(static_cast<int>(i));
			const SKSE::stl::scope_exit popID([] { ImGui::PopID(); });
			ImGui::TableNextRow();
			ImGui::TableNextColumn();
			ImGui::TextUnformatted(settings.DisabledWorldspaces[i].c_str());
			ImGui::TableNextColumn();
			if (ImGui::Button("Remove"))
				removeIndex = i;
		}
	}
	if (removeIndex) {
		auto worldspaces = settings.DisabledWorldspaces;
		worldspaces.erase(worldspaces.begin() + *removeIndex);
		invalidList = !SetDisabledWorldspaces(worldspaces);
	}
}

bool SkySync::SetDisabledWorldspaces(const json& a_worldspaces)
{
	if (!a_worldspaces.is_array() || a_worldspaces.size() > MaxDisabledWorldspaces)
		return false;
	std::vector<std::string> worldspaces;
	worldspaces.reserve(a_worldspaces.size());
	for (const auto& value : a_worldspaces) {
		if (!value.is_string())
			return false;
		const auto& editorID = value.get_ref<const std::string&>();
		if (editorID.empty() || editorID.size() > MaxWorldspaceEditorIDLength ||
			std::ranges::any_of(editorID, [](unsigned char c) { return c < 0x20 || c == 0x7f; }))
			return false;
		if (std::ranges::none_of(worldspaces, [&](const auto& entry) { return _stricmp(entry.c_str(), editorID.c_str()) == 0; }))
			worldspaces.push_back(editorID);
	}
	if (worldspaces != settings.DisabledWorldspaces) {
		settings.DisabledWorldspaces = std::move(worldspaces);
		worldspaceCacheValid = false;
	}
	return true;
}

#ifdef DEVBENCH_BRIDGE_ENABLED
json SkySync::GetWorldspaceStatus() const
{
	return { { "disabledWorldspaces", settings.DisabledWorldspaces }, { "lastWorldspaceEditorID", cachedWorldspaceEditorID },
		{ "lastWorldspaceDisabled", worldspaceDisabled }, { "updatePending", !worldspaceCacheValid } };
}
json SkySync::GetLightingStatus() const
{
	return { { "settings", settings }, { "active", active }, { "lightNightWeight", lightNightWeight },
		{ "moonNightWeight", moonNightWeight }, { "volumetricNightWeight", volumetricNightWeight },
		{ "sunlightFactor", sunlightDimmingFactor }, { "volumetricFactor", volumetricLightingIntensityFactor },
		{ "lightningOverhead", directionalFlashActive }, { "transitioning", shadowFader.transitioning },
		{ "caster", static_cast<uint32_t>(shadowFader.target) }, { "transitionGeneration", celestialTransitionGeneration } };
}
#endif

RE::TESWorldSpace* SkySync::GetCurrentWorldspace()
{
	const auto player = globals::game::player;
	const auto cell = player ? player->GetParentCell() : nullptr;
	return cell ? cell->GetRuntimeData().worldSpace : nullptr;
}

void SkySync::UpdateWorldspace()
{
	if (!loaded || !settings.Enabled) {
		worldspaceCacheValid = false;
		return;
	}
	const auto worldspace = GetCurrentWorldspace();
	if (worldspaceCacheValid && worldspace == cachedWorldspace)
		return;
	const char* editorID = worldspace ? worldspace->GetFormEditorID() : nullptr;
	const bool disabled = editorID && std::ranges::any_of(settings.DisabledWorldspaces, [&](const auto& entry) { return _stricmp(entry.c_str(), editorID) == 0; });
	if (worldspace != cachedWorldspace || disabled != worldspaceDisabled) {
		ResetRuntimeState();
		currentCell = nullptr;
		currentSkyRotation = D3D11_FLOAT32_MAX;
	}
	cachedWorldspace = worldspace;
#ifdef DEVBENCH_BRIDGE_ENABLED
	cachedWorldspaceEditorID = editorID ? editorID : "";
#endif
	worldspaceDisabled = disabled;
	worldspaceCacheValid = true;
}

void SkySync::LoadSettings(json& o_json)
{
	const auto previousWorldspaces = settings.DisabledWorldspaces;
	settings = o_json;
	// Validate the list before converting it so settings cannot allocate an unbounded vector.
	if (const auto worldspaces = o_json.find("DisabledWorldspaces"); worldspaces != o_json.end() && !SetDisabledWorldspaces(*worldspaces)) {
		settings.DisabledWorldspaces = previousWorldspaces;
		logger::warn("[Sky Sync] Invalid DisabledWorldspaces; retaining the previous list");
	}
	worldspaceCacheValid = false;
	const Settings defaults{};
	settings.MoonLightSource = std::clamp(settings.MoonLightSource, static_cast<int32_t>(MoonLightSource::Brightest), static_cast<int32_t>(MoonLightSource::Secunda));
	settings.SunPath = std::clamp(settings.SunPath, static_cast<int32_t>(SunPath::Southern), static_cast<int32_t>(SunPath::Custom));
	settings.CustomAngle = Util::ClampFinite(settings.CustomAngle, -90.0f, 90.0f, defaults.CustomAngle);
	settings.SunriseBeginOffset = Util::ClampFinite(settings.SunriseBeginOffset, -5.0f, 5.0f, defaults.SunriseBeginOffset);
	settings.SunriseEndOffset = Util::ClampFinite(settings.SunriseEndOffset, -5.0f, 5.0f, defaults.SunriseEndOffset);
	settings.SunsetBeginOffset = Util::ClampFinite(settings.SunsetBeginOffset, -5.0f, 5.0f, defaults.SunsetBeginOffset);
	settings.SunsetEndOffset = Util::ClampFinite(settings.SunsetEndOffset, -5.0f, 5.0f, defaults.SunsetEndOffset);
	settings.MinShadowElevation = Util::ClampFinite(settings.MinShadowElevation, 0.0f, MaxShadowElevation, defaults.MinShadowElevation);
	settings.HorizonFadeHours = Util::ClampFinite(settings.HorizonFadeHours, 0.0f, MaxHorizonFadeHours, DefaultHorizonFadeHours);
	settings.HorizonFadeElevation = Util::ClampFinite(settings.HorizonFadeElevation, 0.0f, MaxHorizonFadeElevation, defaults.HorizonFadeElevation);
	settings.HorizonElevation = Util::ClampFinite(settings.HorizonElevation, MinHorizonElevation, 0.0f, defaults.HorizonElevation);
	settings.ShadowTransitionDuration = Util::ClampFinite(settings.ShadowTransitionDuration, 0.0f, 600.0f, defaults.ShadowTransitionDuration);
	settings.NewMoonIntensity = Util::ClampFinite(settings.NewMoonIntensity, 0.0f, 1.0f, defaults.NewMoonIntensity);
	settings.CrescentMoonIntensity = Util::ClampFinite(settings.CrescentMoonIntensity, 0.0f, 1.0f, defaults.CrescentMoonIntensity);
	settings.FullMoonIntensity = Util::ClampFinite(settings.FullMoonIntensity, 0.0f, 1.0f, defaults.FullMoonIntensity);
	if (!settings.Enabled)
		ResetRuntimeState();
	SetSunAngle();
}

void SkySync::SaveSettings(json& o_json)
{
	o_json = settings;
	o_json["DisabledWorldspaces"] = settings.DisabledWorldspaces;
}

void SkySync::RestoreDefaultSettings()
{
	settings = {};
	worldspaceCacheValid = false;
	ResetRuntimeState();
	SetSunAngle();
}

bool SkySync::SetSunlightDimming(bool enabled, float fadeHours)
{
	if (!Util::IsFinite(fadeHours) || fadeHours < 0.0f || fadeHours > MaxHorizonFadeHours)
		return false;
	settings.DimSunlightUnderHorizon = enabled;
	settings.HorizonFadeHours = fadeHours;
	return true;
}

bool SkySync::SetLightingSettings(const json& patch, std::string& error)
{
	if (!SkySyncSettings::Validate(patch, error))
		return false;
	json merged;
	SaveSettings(merged);
	merged.update(patch);
	LoadSettings(merged);
	return true;
}

SkySync::LightingState SkySync::GetLightingState() const
{
	std::scoped_lock lock(lightingStateMutex);
	return publishedLighting;
}

void SkySync::PublishLightingState()
{
	LightingState next;
	next.transitionGeneration = celestialTransitionGeneration;
	next.active = active && loaded && settings.Enabled;
	if (next.active) {
		next.lightNight = lightNightWeight;
		next.moonNight = moonNightWeight;
		next.volumetricNight = volumetricNightWeight;
		next.moonShare = std::clamp(shadowFader.lightWeights.y + shadowFader.lightWeights.z, 0.0f, 1.0f);
		next.volumetricFactor = volumetricLightingIntensityFactor;
		if (const auto sky = globals::game::sky; sky && sky->root) {
			auto direction = sky->root->world.rotate * shadowFader.celestialDir;
			const float length = direction.Unitize();
			if (Util::IsFinite(length) && length > FLT_EPSILON)
				next.celestialDirection = direction;
		}
	}
	std::scoped_lock lock(lightingStateMutex);
	publishedLighting = next;
}

float SkySync::GetVolumetricLightingIntensityFactor() const
{
	return GetLightingState().volumetricFactor;
}

std::optional<float> SkySync::GetMoonLightWeight() const
{
	const auto lighting = GetLightingState();
	return lighting.active ? std::optional{ lighting.moonShare } : std::nullopt;
}

std::optional<RE::NiPoint3> SkySync::GetCelestialLightDirection() const
{
	return GetLightingState().celestialDirection;
}
void SkySync::PostPostLoad()
{
	moonAndStarsLoaded = GetModuleHandle(L"po3_MoonMod.dll");
	if (moonAndStarsLoaded)
		logger::info("[Sky Sync] Moon and Stars detected, compatibility enabled");

	if (GetModuleHandle(L"EVLaS.dll")) {
		DisableOnConflict("EVLaS");
		return;
	}

	if (!AdaptiveBrightness::InstallWeatherColorHook()) {
		DisableOnConflict("weather colour hook unavailable");
		return;
	}
	const auto moonHook = stl::detour_thunk<Moon_Update>(REL::RelocationID(25626, 26169));
	const auto skyHook = stl::detour_thunk<Sky_Update>(REL::RelocationID(25682, 26229));
	if (moonHook != NO_ERROR || skyHook != NO_ERROR) {
		logger::error("[Sky Sync] Native hooks unavailable (moon {}, sky {})", moonHook, skyHook);
		DisableOnConflict("native sky hooks unavailable");
		return;
	}

	gSunPosition = reinterpret_cast<RE::NiPoint3*>(REL::RelocationID(527924, 414871).address());
	gVolumetricLighting = &RE::BSVolumetricLightingRenderData::GetCurrentRenderData();

	logger::info("[Sky Sync] Installed hooks");
}
void SkySync::DataLoaded()
{
	const auto data = RE::TESDataHandler::GetSingleton();
	if (data && (data->LookupLoadedModByName("DVLaSS.esp"sv) || data->LookupLoadedLightModByName("DVLaSS.esp"sv)))
		DisableOnConflict("DVLaSS");
	if (const auto collection = globals::game::gameSettingCollection) {
		gSunAlphaTransTime = collection->GetSetting("fSunAlphaTransTime");
		gWeatherFlashDirectional = collection->GetSetting("fWeatherFlashDirectional");
	}
}
void SkySync::DisableOnConflict(std::string_view conflictName)
{
	DisableForConflict(conflictName);
	settings.Enabled = false;
	ResetRuntimeState();
}

void SkySync::ResetRuntimeState()
{
	RestoreWeatherColors(globals::game::sky);
	RestoreWeatherLensFlares();
	RestoreSkyRotation();
	const bool wasActive = active;
	if (wasActive)
		++celestialTransitionGeneration;
	active = false;
	directionalFlashActive = false;
	sunBelowHorizon = false;
	volumetricNightWeight = lightNightWeight = moonNightWeight = moonlightFade = twilightCap = 0.0f;
	currentDim = sunlightDimmingFactor = volumetricLightingIntensityFactor = 1.0f;
	lastGameHour = -1.0f;
	lastHoursPassed = -1.0f;
	shadowFader.Reset();
	std::fill(std::begin(rawDirections), std::end(rawDirections), RE::NiPoint3{});
	if (wasActive)
		PublishLightingState();
}

void SkySync::RestoreWeatherColors(RE::Sky* sky)
{
	if (sky) {
		sunlightAdjustment.Restore(sky, sky->skyColor[RE::TESWeather::ColorTypes::kSunlight]);
		moonGlareAdjustment.Restore(sky, sky->skyColor[RE::TESWeather::ColorTypes::kMoonGlare]);
	} else {
		sunlightAdjustment = {};
		moonGlareAdjustment = {};
	}
	if (originalVolumetric && gVolumetricLighting) {
		auto current = std::bit_cast<std::array<float, 12>>(*gVolumetricLighting);
		for (size_t i = 0; i < current.size(); ++i)
			if (current[i] == appliedVolumetric[i])
				current[i] = (*originalVolumetric)[i];
		*gVolumetricLighting = std::bit_cast<RE::BSVolumetricLightingRenderData>(current);
	}
	originalVolumetric.reset();
}

void SkySync::BeforeWeatherColors(RE::Sky* sky)
{
	RestoreWeatherColors(sky);
	directionalFlashActive = false;
	volumetricNightWeight = lightNightWeight = moonNightWeight = 0.0f;
}

void SkySync::AfterWeatherColors(RE::Sky* sky)
{
	const auto player = globals::game::player;
	const auto cell = player ? player->GetParentCell() : nullptr;
	if (!loaded || !settings.Enabled || !active || worldspaceDisabled || !sky || !cell ||
		(cell->IsInteriorCell() && !cell->cellFlags.all(static_cast<RE::TESObjectCELL::Flag>(CellFlagExt::kSunlightShadows))))
		return;
	auto& direct = sky->skyColor[RE::TESWeather::ColorTypes::kSunlight];
	auto& moonGlare = sky->skyColor[RE::TESWeather::ColorTypes::kMoonGlare];
	auto light = direct;
	auto moon = moonGlare;
	const float flash = GetDirectionalFlash(sky);
	const bool nightWeather = sunBelowHorizon && sky->currentWeather && sky->mode.get() == RE::Sky::Mode::kFull &&
	                          !sky->extLightingOverride && !sky->currentRoom && !sky->previousRoom;
	volumetricNightWeight = nightWeather && settings.DimVolumetricLighting ? 1.0f : 0.0f;
	const float currentWeight = sky->lastWeather ? Util::ClampFinite(sky->currentWeatherPct, 0.0f, 1.0f, 1.0f) : 1.0f;
	const float lastWeight = sky->lastWeather ? 1.0f - currentWeight : 0.0f;
	if (nightWeather) {
		auto nightBlend = [&](RE::TESWeather::ColorType type) {
			auto color = [type](const RE::TESWeather* weather) {
				return weather ? weather->colorData[type][RE::TESWeather::ColorTime::kNight] : RE::Color{};
			};
			return RE::Sky::COLOR_BLEND{ { color(sky->currentWeather), {}, color(sky->lastWeather), {} }, { currentWeight, 0.0f, lastWeight, 0.0f } };
		};
		if (settings.DimSunlightUnderHorizon) {
			auto blend = nightBlend(RE::TESWeather::ColorTypes::kSunlight);
			sky->SetColor(light, &blend, flash);
			lightNightWeight = 1.0f;
		}
		auto blend = nightBlend(RE::TESWeather::ColorTypes::kMoonGlare);
		RE::NiColor nightMoon;
		sky->SetColor(nightMoon, &blend, 0.0f);
		moonNightWeight = twilightCap;
		moon += (nightMoon - moon) * moonNightWeight;
	}
	const float casterFactor = shadowFader.intensityFactor * shadowFader.casterFade;
	sunlightDimmingFactor = casterFactor * (settings.DimSunlightUnderHorizon ? currentDim : 1.0f);
	const RE::NiColor flashLight{ std::min(flash, std::max(light.red, 0.0f)), std::min(flash, std::max(light.green, 0.0f)), std::min(flash, std::max(light.blue, 0.0f)) };
	directionalFlashActive = flashLight.red > 0.0f || flashLight.green > 0.0f || flashLight.blue > 0.0f;
	light = (light - flashLight) * sunlightDimmingFactor + flashLight;
	sunlightAdjustment.Set(sky, direct, light);
	moonGlareAdjustment.Set(sky, moonGlare, moon);
	volumetricLightingIntensityFactor = casterFactor * (settings.DimVolumetricLighting ? currentDim : 1.0f);
	if (gVolumetricLighting) {
		const auto original = std::bit_cast<std::array<float, 12>>(*gVolumetricLighting);
		auto adjusted = nightWeather && settings.DimVolumetricLighting ? BlendNightVolumetricLighting(sky, currentWeight, lastWeight) : *gVolumetricLighting;
		adjusted.intensity *= volumetricLightingIntensityFactor;
		const auto values = std::bit_cast<std::array<float, 12>>(adjusted);
		if (std::ranges::all_of(values, [](float value) { return Util::IsFinite(value); }) && values != original) {
			originalVolumetric = original;
			appliedVolumetric = values;
			*gVolumetricLighting = adjusted;
		}
	}
}
float SkySync::GetDirectionalFlash(const RE::Sky* sky)
{
	// Sky::SetColor caps the added flash at 1
	return sky && !sky->lastWeather && gWeatherFlashDirectional && gWeatherFlashDirectional->GetType() == RE::Setting::Type::kFloat ?
	           Util::ClampFinite(gWeatherFlashDirectional->GetFloat() * sky->flash, 0.0f, 1.0f, 0.0f) :
	           0.0f;
}
RE::BSVolumetricLightingRenderData SkySync::GetDefaultVolumetricLighting()
{
	// Resolve once but read live, as the console can change them
	static const auto intensity = RE::GetINISetting("fVolumetricLightingIntensity:Display");
	static const auto customColorContribution = RE::GetINISetting("fVolumetricLightingCustomColorContribution:Display");
	static const auto densityContribution = RE::GetINISetting("fVolumetricLightingDensityContribution:Display");
	static const auto densityScale = RE::GetINISetting("fVolumetricLightingDensityScale:Display");
	static const auto windSpeedScale = RE::GetINISetting("fVolumetricLightingWindSpeedScale:Display");
	static const auto windFallingSpeed = RE::GetINISetting("fVolumetricLightingWindFallingSpeed:Display");
	static const auto phaseContribution = RE::GetINISetting("fVolumetricLightingPhaseContribution:Display");
	static const auto phaseScattering = RE::GetINISetting("fVolumetricLightingPhaseScattering:Display");
	static const auto rangeFactor = RE::GetINISetting("fVolumetricLightingRangeFactor:Display");

	auto value = [](const RE::Setting* setting) { return setting && setting->GetType() == RE::Setting::Type::kFloat ? setting->GetFloat() : 0.0f; };
	return {
		value(intensity),
		{ value(customColorContribution) },
		{ 1.0f, 1.0f, 1.0f },
		{ value(densityContribution), value(densityScale), value(windSpeedScale), value(windFallingSpeed) },
		{ value(phaseContribution), value(phaseScattering) },
		{ value(rangeFactor) }
	};
}
RE::BSVolumetricLightingRenderData SkySync::BlendNightVolumetricLighting(const RE::Sky* sky, float currentWeight, float lastWeight)
{
	auto nightVolumetricLighting = [](const RE::TESWeather* weather) {
		const auto form = weather ? weather->volumetricLighting[RE::TESWeather::ColorTime::kNight] : nullptr;
		return form ? static_cast<const RE::BSVolumetricLightingRenderData&>(*form) : GetDefaultVolumetricLighting();
	};

	// Vanilla accumulates the render data as a flat array of floats
	constexpr size_t FloatCount = sizeof(RE::BSVolumetricLightingRenderData) / sizeof(float);
	static_assert(FloatCount * sizeof(float) == sizeof(RE::BSVolumetricLightingRenderData));
	RE::BSVolumetricLightingRenderData result{};
	auto accumulate = [&](const RE::BSVolumetricLightingRenderData& data, float weight) {
		const auto source = std::bit_cast<std::array<float, FloatCount>>(data);
		auto target = std::bit_cast<std::array<float, FloatCount>>(result);
		for (size_t i = 0; i < FloatCount; ++i)
			target[i] += source[i] * weight;
		result = std::bit_cast<RE::BSVolumetricLightingRenderData>(target);
	};

	accumulate(nightVolumetricLighting(sky->currentWeather), currentWeight);
	if (lastWeight > 0.0f)
		accumulate(nightVolumetricLighting(sky->lastWeather), lastWeight);
	return result;
}
void SkySync::ApplyWeatherLensFlareSetting(const RE::Sky* sky)
{
	if (!sky || !loaded || !settings.Enabled || worldspaceDisabled || settings.EnableSunLensFlare) {
		RestoreWeatherLensFlares();
		return;
	}

	auto suppress = [this](RE::TESWeather* weather) {
		if (!weather || !weather->sunGlareLensFlare)
			return;

		auto [entry, inserted] = suppressedWeatherLensFlares.try_emplace(weather, weather->sunGlareLensFlare);
		// Preserve a replacement made by another system while this toggle was active.
		if (!inserted)
			entry->second = weather->sunGlareLensFlare;
		weather->sunGlareLensFlare = nullptr;
	};

	suppress(sky->currentWeather);
	suppress(sky->lastWeather);
}
void SkySync::RestoreWeatherLensFlares()
{
	for (const auto& [weather, lensFlare] : suppressedWeatherLensFlares) {
		// Never overwrite a flare another system already restored or replaced.
		if (weather && !weather->sunGlareLensFlare)
			weather->sunGlareLensFlare = lensFlare;
	}
	suppressedWeatherLensFlares.clear();
}

void SkySync::Sky_Update::thunk(RE::Sky* sky, float deltaTime)
{
	auto& sync = globals::features::skySync;
	const uint64_t loadFrame = globals::state ? globals::state->worldLoadTransitionStartFrame.load(std::memory_order_acquire) : 0;
	if (loadFrame != sync.lastWorldLoadFrame) {
		sync.ResetRuntimeState();
		sync.worldspaceCacheValid = false;
		sync.moonPhaseKnown.fill(false);
		sync.lastWorldLoadFrame = loadFrame;
	}
	sync.RestoreWeatherColors(sky);
	sync.UpdateWorldspace();
	if (!sync.loaded || !sync.settings.Enabled || sync.worldspaceDisabled)
		sync.ResetRuntimeState();
	sync.ApplyWeatherLensFlareSetting(sky);
	func(sky, deltaTime);
	sync.Update(sky);
}

void SkySync::Update(const RE::Sky* sky)
{
	const auto player = globals::game::player;
	if (!loaded || !settings.Enabled || worldspaceDisabled || !sky || !player || !sky->currentClimate ||
		!sky->sun || !sky->sun->light || !sky->sun->root || !sky->sun->sunBase || !sky->sun->sunGlareNode || !sky->root || !gSunPosition) {
		ResetRuntimeState();
		return;
	}
	const auto cell = player->GetParentCell();
	if (!cell || (cell->IsInteriorCell() && !cell->cellFlags.all(static_cast<RE::TESObjectCELL::Flag>(CellFlagExt::kSunlightShadows)))) {
		ResetRuntimeState();
		return;
	}
	const float hour = sky->currentGameHour;
	if (!Util::IsFinite(hour) || hour < 0.0f || hour > HoursPerDay || !timings.Update(sky->currentClimate)) {
		ResetRuntimeState();
		return;
	}
	const float time = hour == HoursPerDay ? 0.0f : hour;
	bool immediate = !active;
	if (cell != currentCell || adjustedSkyRoot.get() != sky->root.get()) {
		immediate |= !currentCell || cell->IsInteriorCell() != currentCellInterior || cell->GetRuntimeData().worldSpace != currentCellWorldspace;
		SetSkyRotation(sky, cell);
	}
	active = true;
	const auto worldspace = player->GetWorldspace();
	altitude = worldspace ? player->GetPositionZ() - worldspace->GetDefaultWaterHeight() : 0.0f;
	if (!Util::IsFinite(altitude))
		altitude = 0.0f;
	const auto sunDir = GetSunDirectionAtHour(time);
	const float height = GetHeightAboveHorizon(sunDir);
	ProcessSun(sky, sunDir, height);
	ProcessMoon(sky->masser, Caster::Masser);
	ProcessMoon(sky->secunda, Caster::Secunda);
	std::copy(std::begin(directions), std::end(directions), std::begin(rawDirections));
	sunBelowHorizon = height < 0.0f;
	if (!sunBelowHorizon)
		HoldLowSunDirection(time, sunDir, directions[0]);
	const float advance = UpdateFadeClock(time);
	const bool wasTransitioning = shadowFader.transitioning;
	const Caster previousTarget = shadowFader.target;
	shadowFader.Update(sky, directions, intensities, settings.ShadowTransitionDuration, advance, immediate);
	if (immediate || ((wasTransitioning || previousTarget != shadowFader.target) && !shadowFader.transitioning))
		++celestialTransitionGeneration;
	twilightCap = GetTwilightCap(time, height);
	UpdateMoonlightFade(advance / SecondsPerGameHour, immediate);
	currentDim = sunBelowHorizon ? moonlightFade * GetHorizonDim(GetHeightAboveHorizon(shadowFader.dimDir)) : GetHorizonDim(height);
	PublishLightingState();
}
float SkySync::UpdateFadeClock(float hour)
{
	float advance = 0.0f;
	if (const auto calendar = globals::game::calendar) {
		if (calendar->timeScale && globals::game::deltaTime) {
			const float elapsed = *globals::game::deltaTime * calendar->GetTimescale();
			if (Util::IsFinite(elapsed))
				advance = std::max(elapsed, 0.0f);
		}
		// Absolute time disambiguates long waits; smaller steps use the finer hour clock.
		const float hoursPassed = calendar->GetHoursPassed();
		if (Util::IsFinite(hoursPassed) && hoursPassed >= 0.0f) {
			if (lastHoursPassed >= 0.0f) {
				const float elapsedHours = std::abs(hoursPassed - lastHoursPassed);
				if (elapsedHours >= HoursPerDay * 0.5f)
					advance = std::max(advance, std::min(elapsedHours, HoursPerDay) * SecondsPerGameHour);
			}
			lastHoursPassed = hoursPassed;
		} else {
			lastHoursPassed = -1.0f;
		}
	} else {
		lastHoursPassed = -1.0f;
	}
	if (lastGameHour >= 0.0f)
		advance = std::max(advance, std::abs(std::remainder(hour - lastGameHour, HoursPerDay)) * SecondsPerGameHour);
	lastGameHour = hour;
	return std::min(advance, HoursPerDay * SecondsPerGameHour);
}
float SkySync::GetHeightAboveHorizon(const RE::NiPoint3& dir) const
{
	return DirectX::XMScalarASinEst(std::clamp(dir.z, -1.0f, 1.0f)) - DirectX::XMConvertToRadians(settings.HorizonElevation);
}
float SkySync::GetHorizonDim(float heightAboveHorizon) const
{
	// Elevation-based so every path fades over the same arc, however long it lingers near the horizon
	const float fadeRadians = std::max(DirectX::XMConvertToRadians(settings.HorizonFadeElevation), FLT_EPSILON);
	return std::clamp(heightAboveHorizon / fadeRadians, 0.0f, 1.0f);
}
void SkySync::UpdateMoonlightFade(float advanceHours, bool immediate)
{
	const float target = sunBelowHorizon ? 1.0f : 0.0f;
	const float step = GetMoonlightFadeProgress(advanceHours);
	moonlightFade = std::min(immediate ? target : std::clamp(target, moonlightFade - step, moonlightFade + step), twilightCap);
}
float SkySync::GetTwilightCap(float hour, float sunHeight) const
{
	if (sunHeight >= 0.0f)
		return 0.0f;

	// Derived from the clock rather than accumulated, so scrubbing either way gives the same light
	const float sunriseHorizon = timings.sunrise;
	const float hoursToSunrise = WrapHour(sunriseHorizon - hour);
	const float hoursSinceHandover = WrapHour(hour - GetSunCrossing(DirectX::XMConvertToRadians(settings.HorizonElevation), false).hour);
	if (hoursToSunrise < hoursSinceHandover)
		return GetHorizonDim(-sunHeight);
	return std::min(GetMoonlightFadeProgress(hoursSinceHandover), 1.0f);
}

const SkySync::SunCrossing& SkySync::GetSunCrossing(float elevation, bool rising) const
{
	const size_t index = rising ? 0 : (elevation == DirectX::XMConvertToRadians(settings.HorizonElevation) ? 2 : 1);
	auto& cache = sunCrossings[index];
	const std::array key{ timings.sunrise, timings.sunset, sunAngle, elevation, settings.UseAlternateSunPath ? 1.0f : 0.0f, rising ? 1.0f : 0.0f };
	if (cache.valid && cache.key == key)
		return cache;
	const float halfNight = (HoursPerDay - (timings.sunset - timings.sunrise)) * 0.5f;
	float above = (timings.sunrise + timings.sunset) * 0.5f;
	float below = rising ? timings.sunrise - halfNight : timings.sunset + halfNight;
	for (int i = 0; i < SunCrossingSearchIterations; ++i) {
		const float middle = (above + below) * 0.5f;
		const float height = DirectX::XMScalarASinEst(std::clamp(GetSunDirectionAtHour(middle).z, -1.0f, 1.0f));
		(height >= elevation ? above : below) = middle;
	}
	cache = { key, below, GetSunDirectionAtHour(below), true };
	return cache;
}

void SkySync::HoldLowSunDirection(float hour, const RE::NiPoint3& sunDir, RE::NiPoint3& shadowDir) const
{
	const float minimum = DirectX::XMConvertToRadians(settings.MinShadowElevation);
	if (DirectX::XMScalarASinEst(std::clamp(sunDir.z, -1.0f, 1.0f)) < minimum) {
		const float phase = GetAlternateSunPhase(hour, timings.sunrise, timings.sunset);
		const bool rising = phase < DirectX::XM_PIDIV2 || phase >= 3.0f * DirectX::XM_PIDIV2;
		shadowDir = GetSunCrossing(minimum, rising).direction;
	}
}

RE::NiPoint3 SkySync::GetSunDirectionAtHour(float hour) const
{
	return settings.UseAlternateSunPath ? CalculateAlternateSunDirection(hour, timings.sunrise, timings.sunset, sunAngle) :
	                                      CalculateVanillaSunDirection(hour, timings.sunrise, timings.sunset);
}
RE::NiPoint3 SkySync::CalculateVanillaSunDirection(float hour, float sunrise, float sunset)
{
	const float dayLength = sunset - sunrise;
	const float hoursSinceSunrise = WrapHour(hour - sunrise);
	const bool day = hoursSinceSunrise < dayLength;
	const float x = day ? (1.0f - 2.0f * hoursSinceSunrise / dayLength) * SunPeakDistance :
	                      (2.0f * (hoursSinceSunrise - dayLength) / (HoursPerDay - dayLength) - 1.0f) * SunPeakDistance;
	const float z = day ? SunPeakDistance - std::abs(x) : std::abs(x) - SunPeakDistance;
	RE::NiPoint3 dir{ x, VanillaSunOffsetY, z };
	dir.Unitize();
	return dir;
}
float SkySync::WrapHour(float hour)
{
	const float wrapped = std::fmod(hour, HoursPerDay);
	return wrapped < 0.0f ? wrapped + HoursPerDay : wrapped;
}

float SkySync::GetAlternateSunPhase(float hour, float sunrise, float sunset)
{
	const float dayLength = sunset - sunrise;
	const float hoursSinceSunrise = WrapHour(hour - sunrise);
	if (hoursSinceSunrise < dayLength)
		return DirectX::XM_PI * hoursSinceSunrise / dayLength;
	return DirectX::XM_PI * (1.0f + (hoursSinceSunrise - dayLength) / (HoursPerDay - dayLength));
}
RE::NiPoint3 SkySync::CalculateAlternateSunDirection(float hour, float sunrise, float sunset, float sunAngle)
{
	float sinPhi, cosPhi, sinTilt, cosTilt;
	DirectX::XMScalarSinCosEst(&sinPhi, &cosPhi, GetAlternateSunPhase(hour, sunrise, sunset));
	DirectX::XMScalarSinCosEst(&sinTilt, &cosTilt, DirectX::XMConvertToRadians(sunAngle));

	RE::NiPoint3 dir{ cosPhi, -sinPhi * cosTilt, sinPhi * sinTilt };
	dir.Unitize();  // unit by construction, up to the estimates' error
	return dir;
}
void SkySync::SetSunAngle()
{
	switch (static_cast<SunPath>(settings.SunPath)) {
	case SunPath::Southern:
		sunAngle = SouthernSunAngle;
		break;
	case SunPath::Northern:
		sunAngle = NorthernSunAngle;
		break;
	case SunPath::Vanilla:
		sunAngle = VanillaSunAngle;
		break;
	case SunPath::Custom:
		sunAngle = 90.0f + settings.CustomAngle;
		break;
	default:;
	}
}

void SkySync::RestoreSkyRotation()
{
	if (adjustedSkyRoot && adjustedSkyRoot->local.rotate == appliedSkyRotation) {
		adjustedSkyRoot->local.rotate = originalSkyRotation;
		RE::NiUpdateData updateData;
		adjustedSkyRoot->Update(updateData);
	}
	adjustedSkyRoot.reset();
	currentSkyRotation = D3D11_FLOAT32_MAX;
	currentCell = nullptr;
	currentCellWorldspace = nullptr;
}

void SkySync::SetSkyRotation(const RE::Sky* sky, RE::TESObjectCELL* cell)
{
	if (cell->IsInteriorCell() && cell->cellState == static_cast<RE::TESObjectCELL::CellState>(0))
		return;
	const float rotation = cell->GetNorthRotation();
	if (!Util::IsFinite(rotation))
		return;
	if (adjustedSkyRoot.get() != sky->root.get()) {
		RestoreSkyRotation();
		adjustedSkyRoot = sky->root;
		originalSkyRotation = sky->root->local.rotate;
	}
	currentCell = cell;
	currentCellInterior = cell->IsInteriorCell();
	currentCellWorldspace = cell->GetRuntimeData().worldSpace;
	if (rotation == currentSkyRotation)
		return;
	currentSkyRotation = rotation;
	appliedSkyRotation = RE::NiMatrix3{ RE::NiPoint3{ 0.0f, 0.0f, -rotation } };
	sky->root->local.rotate = appliedSkyRotation;
	RE::NiUpdateData updateData;
	sky->root->Update(updateData);
}

void SkySync::ProcessSun(const RE::Sky* sky, const RE::NiPoint3& dir, float height)
{
	float distance = sky->sun->root->local.translate.Length();
	if (settings.UseAlternateSunPath) {
		const float phase = GetAlternateSunPhase(sky->currentGameHour, timings.sunrise, timings.sunset);
		distance = std::lerp(SunHorizonDistance, SunPeakDistance, std::max(DirectX::XMScalarSinEst(phase), 0.0f));
	}
	if (!Util::IsFinite(distance) || distance <= FLT_EPSILON)
		distance = SunPeakDistance;
	directions[0] = GetApparentDirection(dir, altitude);
	SetSunPosition(sky->sun, directions[0], distance);
	FadeSunAtHorizon(sky, height);
	intensities[0] = 1.0f;
}
void SkySync::FadeSunAtHorizon(const RE::Sky* sky, float sunHeight)
{
	if (!sky || !sky->sun || !Util::IsFinite(sunHeight))
		return;
	const float fade = std::clamp((sunHeight - DirectX::XMConvertToRadians(SunDiscFadeStartElevation)) / DirectX::XMConvertToRadians(SunDiscFadeElevation), 0.0f, 1.0f);
	// Rebuilt the way Sun::Update blends it, since its own glare alpha already carries the clock-based fade
	const auto weatherGlare = [](const RE::TESWeather* weather, float weight) {
		return weather ? static_cast<uint8_t>(weather->data.sunGlare) * SunGlareScale * weight : 0.0f;
	};
	const float weight = sky->lastWeather ? Util::ClampFinite(sky->currentWeatherPct, 0.0f, 1.0f, 1.0f) : 1.0f;
	const float glare = weatherGlare(sky->currentWeather, weight) + weatherGlare(sky->lastWeather, 1.0f - weight);

	const std::pair<RE::BSTriShape*, float> alphas[] = { { sky->sun->sunBase.get(), fade }, { sky->sun->sunGlare.get(), glare * fade } };
	for (const auto& [geometry, alpha] : alphas) {
		if (const auto prop = geometry ? skyrim_cast<RE::BSSkyShaderProperty*>(geometry->GetGeometryRuntimeData().shaderProperty.get()) : nullptr)
			prop->kBlendColor.alpha = alpha;
	}
}

void SkySync::ProcessMoon(const RE::Moon* moon, Caster type)
{
	const size_t index = static_cast<size_t>(type);
	directions[index] = {};
	intensities[index] = 0.0f;
	if (!moon || !moon->root || !moon->moonNode || !moon->moonMesh ||
		moon->root->GetFlags().any(RE::NiAVObject::Flag::kHidden) || moon->moonNode->GetFlags().any(RE::NiAVObject::Flag::kHidden))
		return;
	auto direction = GetApparentDirection(moon->root->local.rotate.GetVectorY(), altitude);
	if (direction == RE::NiPoint3{})
		return;
	SetMoonDirection(moon, direction);
	if (moonAndStarsLoaded)
		direction = { direction.y, -direction.x, direction.z };
	directions[index] = direction;
	const auto source = static_cast<MoonLightSource>(settings.MoonLightSource);
	if ((source == MoonLightSource::Masser && type != Caster::Masser) || (source == MoonLightSource::Secunda && type != Caster::Secunda))
		return;
	const auto property = skyrim_cast<RE::BSSkyShaderProperty*>(moon->moonMesh->GetGeometryRuntimeData().shaderProperty.get());
	if (!property)
		return;
	const auto phase = moonPhases[index - 1];
	const float phaseWeight = (std::abs(static_cast<float>(phase) - static_cast<float>(RE::Moon::Phases::Phase::kNewMoon)) - 1.0f) / 3.0f;
	const float phaseIntensity = phase == RE::Moon::Phases::Phase::kNewMoon ? settings.NewMoonIntensity : std::lerp(settings.CrescentMoonIntensity, settings.FullMoonIntensity, phaseWeight);
	intensities[index] = Util::ClampFinite(property->kBlendColor.alpha, 0.0f, 1.0f, 0.0f) * phaseIntensity *
	                     (type == Caster::Secunda ? 0.67f : 1.0f) * GetHorizonDim(GetHeightAboveHorizon(direction));
}
RE::NiPoint3 SkySync::GetApparentDirection(const RE::NiPoint3& dir, const float altitude)
{
	if (!Util::IsFinite(dir.x) || !Util::IsFinite(dir.y) || !Util::IsFinite(dir.z))
		return {};
	const float dipAngle = -std::atan(altitude / RenderDistance);
	float sinPhi, cosPhi;
	DirectX::XMScalarSinCosEst(&sinPhi, &cosPhi, dipAngle);

	const auto rotationAxis = dir.UnitCross({ 0.0f, 0.0f, 1.0f });
	const float axisDotDir = rotationAxis.Dot(dir);
	const auto axisCrossDir = rotationAxis.Cross(dir);
	const float oneMinusCosPhi = 1.0f - cosPhi;

	const float x = dir.x * cosPhi + axisCrossDir.x * sinPhi + rotationAxis.x * (axisDotDir * oneMinusCosPhi);
	const float y = dir.y * cosPhi + axisCrossDir.y * sinPhi + rotationAxis.y * (axisDotDir * oneMinusCosPhi);
	const float z = dir.z * cosPhi + axisCrossDir.z * sinPhi + rotationAxis.z * (axisDotDir * oneMinusCosPhi);

	RE::NiPoint3 rotated = { x, y, z };
	const float length = rotated.Unitize();
	if (!Util::IsFinite(length) || length <= FLT_EPSILON)
		return {};
	return rotated;
}
inline void SkySync::SetSunPosition(const RE::Sun* sun, const RE::NiPoint3& dir, const float distance)
{
	const auto position = dir * distance;
	sun->root->local.translate = position;
	sun->sunGlareNode->local.translate = position;
	*gSunPosition = position;
}
inline void SkySync::SetMoonDirection(const RE::Moon* moon, const RE::NiPoint3& dir)
{
	auto& m = moon->root->local.rotate;
	m.entry[0][1] = dir.x;
	m.entry[1][1] = dir.y;
	m.entry[2][1] = dir.z;
}
void SkySync::ShadowFader::Reset()
{
	lightWeights = float3{ 1.0f, 0.0f, 0.0f };
	startLightWeights = lightWeights;
	target = source = Caster::Sun;
	fadeTimer = 0.0f;
	immediateTransitionRemaining = 0.0f;
	transitioning = false;
	intensityFactor = startIntensityFactor = 1.0f;
	casterFade = startCasterFade = 1.0f;
}
void SkySync::ShadowFader::Update(const RE::Sky* sky, RE::NiPoint3 dirs[], float intensities[], float fadeDuration, float fadeAdvance, bool a_immediateTransition)
{
	auto isValidDir = [](const RE::NiPoint3& d) { return d.x != 0.0f || d.y != 0.0f || d.z != 0.0f; };

	if (fadeDuration > 0.0f && a_immediateTransition)
		immediateTransitionRemaining = fadeDuration;
	else
		immediateTransitionRemaining = std::max(immediateTransitionRemaining - fadeAdvance, 0.0f);

	Caster best;

	if (globals::features::skySync.sunBelowHorizon) {
		// A moon that gives no light (wrong source, below the horizon) must not hold off the zenith fallback
		auto isLit = [&](Caster moon) { return isValidDir(dirs[static_cast<int>(moon)]) && intensities[static_cast<int>(moon)] > 0.0f; };
		const bool masserValid = isLit(Caster::Masser);
		const bool secundaValid = isLit(Caster::Secunda);

		if (!masserValid && !secundaValid)
			best = Caster::Zenith;
		else if (!masserValid)
			best = Caster::Secunda;
		else if (!secundaValid || intensities[static_cast<int>(Caster::Secunda)] <= intensities[static_cast<int>(Caster::Masser)])
			best = Caster::Masser;
		else
			best = Caster::Secunda;
	} else {
		best = Caster::Sun;
	}

	auto casterDir = [&](Caster c) {
		return c == Caster::Zenith ? ZenithDirection : dirs[static_cast<int>(c)];
	};
	const RE::NiPoint3 celestialTargetDir = best == Caster::Zenith ? ZenithDirection : globals::features::skySync.rawDirections[static_cast<int>(best)];

	// If best source changed, begin a new transition
	if (best != target) {
		source = target;
		target = best;
		startDir = currentDir;
		// A fully dark fallback has no outgoing light; interrupted fades still do.
		startIntensityFactor = source == Caster::Zenith && casterFade == 0.0f ? 0.0f : intensityFactor;
		startCasterFade = casterFade;
		startCelestialDir = celestialDir;
		startLightWeights = lightWeights;
		fadeTimer = 0.0f;
		transitioning = true;
	}

	const RE::NiPoint3 targetDir = casterDir(target);
	const float targetCasterFade = target == Caster::Zenith ? 0.0f : 1.0f;
	const float3 targetLightWeights = {
		target == Caster::Sun ? 1.0f : 0.0f,
		target == Caster::Masser ? 1.0f : 0.0f,
		target == Caster::Secunda ? 1.0f : 0.0f
	};

	if (!transitioning) {
		currentDir = dimDir = targetDir;
		celestialDir = celestialTargetDir;
		lightWeights = targetLightWeights;
		intensityFactor = 1.0f;
		casterFade = targetCasterFade;
		immediateTransitionRemaining = 0.0f;
		SetLighting(sky, currentDir);
		return;
	}

	const float effectiveFadeAdvance = immediateTransitionRemaining > 0.0f ? fadeDuration : fadeAdvance;
	fadeTimer = std::min(fadeTimer + effectiveFadeAdvance, fadeDuration);
	const float t = Progress(fadeDuration);
	lightWeights = float3{
		std::lerp(startLightWeights.x, targetLightWeights.x, t),
		std::lerp(startLightWeights.y, targetLightWeights.y, t),
		std::lerp(startLightWeights.z, targetLightWeights.z, t)
	};

	currentDir = {
		std::lerp(startDir.x, targetDir.x, t),
		std::lerp(startDir.y, targetDir.y, t),
		std::lerp(startDir.z, targetDir.z, t)
	};
	// Opposite start and target directions cancel at the midpoint; pass through straight up instead
	if (currentDir.Unitize() <= FLT_EPSILON)
		currentDir = ZenithDirection;
	celestialDir = {
		std::lerp(startCelestialDir.x, celestialTargetDir.x, t),
		std::lerp(startCelestialDir.y, celestialTargetDir.y, t),
		std::lerp(startCelestialDir.z, celestialTargetDir.z, t)
	};
	if (celestialDir.Unitize() <= FLT_EPSILON)
		celestialDir = ZenithDirection;

	if (t >= 1.0f) {
		currentDir = targetDir;
		celestialDir = celestialTargetDir;
		transitioning = false;
		immediateTransitionRemaining = 0.0f;
	}

	// The zenith is only a stand-in, so a swing to or from it is dimmed by the real caster's elevation;
	// startDir is only a fallback for a hidden source, as it is mid-swing when a transition was interrupted
	if (target == Caster::Zenith) {
		const RE::NiPoint3 sourceDir = casterDir(source);
		dimDir = isValidDir(sourceDir) ? sourceDir : startDir;
	} else {
		dimDir = source == Caster::Zenith ? targetDir : currentDir;
	}

	// Fade out as the direction leaves the old caster and back in as it reaches the new one
	const float fadeOut = startIntensityFactor * ComputeAlignmentFactor(currentDir, startDir);
	intensityFactor = std::max(fadeOut, ComputeAlignmentFactor(currentDir, targetDir));
	casterFade = std::lerp(startCasterFade, targetCasterFade, t);
	SetLighting(sky, currentDir);
}
void SkySync::ShadowFader::SetLighting(const RE::Sky* sky, RE::NiPoint3 dir)
{
	if (globals::features::skySync.directionalFlashActive)
		dir = ZenithDirection;
	else
		ClampDirection(dir);

	RE::NiMatrix3& m = sky->sun->light->local.rotate;
	m.entry[0][0] = -dir.x;
	m.entry[1][0] = -dir.y;
	m.entry[2][0] = -dir.z;

	RE::NiUpdateData updateData;
	sky->sun->light->Update(updateData);
}
inline void SkySync::ShadowFader::SetDirection(RE::NiPoint3& dir, float headingRadians, float elevRadians)
{
	float sinElev, cosElev, sinHeading, cosHeading;
	DirectX::XMScalarSinCosEst(&sinElev, &cosElev, elevRadians);
	DirectX::XMScalarSinCosEst(&sinHeading, &cosHeading, headingRadians);

	dir.x = cosElev * cosHeading;
	dir.y = cosElev * sinHeading;
	dir.z = sinElev;
}
inline void SkySync::ShadowFader::SetElevation(RE::NiPoint3& dir, float elevRadians)
{
	SetDirection(dir, std::atan2(dir.y, dir.x), elevRadians);
}
float SkySync::ShadowFader::ComputeAlignmentFactor(const RE::NiPoint3& current, const RE::NiPoint3& target)
{
	const float dot = std::clamp(current.Dot(target), -1.0f, 1.0f);
	const float angle = DirectX::XMConvertToDegrees(DirectX::XMScalarACosEst(dot));

	return std::clamp((AlignmentFadeEndAngle - angle) / (AlignmentFadeEndAngle - AlignmentFadeStartAngle), 0.0f, 1.0f);
}
inline void SkySync::ShadowFader::ClampDirection(RE::NiPoint3& dir)
{
	const float minDegrees = globals::features::skySync.settings.MinShadowElevation;
	const float minElev = DirectX::XMConvertToRadians(minDegrees);
	const float elev = DirectX::XMScalarASinEst(std::clamp(dir.z, -1.0f, 1.0f));
	if (elev >= minElev)
		return;

	SetElevation(dir, minElev);
}
bool SkySync::ClimateTimings::Update(const RE::TESClimate* climate)
{
	const auto& timing = climate->timing;
	// Invalid weather intervals cannot safely define a colour or caster handoff.
	if (timing.sunrise.begin > timing.sunrise.end || timing.sunrise.end > timing.sunset.begin ||
		timing.sunset.begin > timing.sunset.end || timing.sunset.end > HoursPerDay * 6.0f)
		return false;
	weatherSunriseBegin = timing.sunrise.begin / 6.0f;
	weatherSunriseMiddle = (timing.sunrise.begin + timing.sunrise.end) / 12.0f;
	weatherSunsetMiddle = (timing.sunset.begin + timing.sunset.end) / 12.0f;
	weatherSunsetEnd = timing.sunset.end / 6.0f;

	const float SunriseBeginOffset = globals::features::skySync.settings.SunriseBeginOffset;
	const float SunriseEndOffset = globals::features::skySync.settings.SunriseEndOffset;
	const float SunsetBeginOffset = globals::features::skySync.settings.SunsetBeginOffset;
	const float SunsetEndOffset = globals::features::skySync.settings.SunsetEndOffset;

	sunriseBegin = (climate->timing.sunrise.begin / 6.0f) + SunriseBeginOffset;
	sunriseEnd = (climate->timing.sunrise.end / 6.0f) + SunriseEndOffset;
	sunsetBegin = (climate->timing.sunset.begin / 6.0f) + SunsetBeginOffset;
	sunsetEnd = (climate->timing.sunset.end / 6.0f) + SunsetEndOffset;
	// Basic ordering guarantees (prevents divide-by-zero / negative duration paths).
	constexpr float kMinGapHours = 0.1f;
	if (sunriseEnd <= sunriseBegin)
		sunriseEnd = sunriseBegin + kMinGapHours;
	if (sunsetEnd <= sunsetBegin)
		sunsetEnd = sunsetBegin + kMinGapHours;
	if (sunsetBegin <= sunriseEnd)
		sunsetBegin = sunriseEnd + kMinGapHours;
	if (sunsetEnd <= sunsetBegin)
		sunsetEnd = sunsetBegin + kMinGapHours;
	const auto& sync = globals::features::skySync;
	const float halfTransition = sync.settings.UseAlternateSunPath ? AlternateSunHorizonOffsetHours :
	                                                                 (gSunAlphaTransTime && gSunAlphaTransTime->GetType() == RE::Setting::Type::kFloat ? Util::ClampFinite(gSunAlphaTransTime->GetFloat(), 0.0f, 12.0f, DefaultSunAlphaTransTime) : DefaultSunAlphaTransTime) * 0.5f;
	sunrise = (sunriseBegin + sunriseEnd) * 0.5f - halfTransition;
	sunset = (sunsetBegin + sunsetEnd) * 0.5f + halfTransition;
	return Util::IsFinite(sunrise) && Util::IsFinite(sunset) && sunset - sunrise >= kMinGapHours && sunset - sunrise <= HoursPerDay - kMinGapHours;
}
void SkySync::Moon_Update::thunk(RE::Moon* moon, RE::Sky* sky, float deltaTime)
{
	const auto updateMoonTexture = moon ? moon->updateMoonTexture : false;

	func(moon, sky, deltaTime);
	if (!moon || !sky || !moon->moonMesh || (moon != sky->masser && moon != sky->secunda))
		return;
	const size_t index = moon == sky->masser ? 0 : 1;
	auto& singleton = globals::features::skySync;
	if (!singleton.loaded || !singleton.settings.Enabled || singleton.worldspaceDisabled) {
		singleton.moonPhaseKnown[index] = false;
		return;
	}

	if (!singleton.moonPhaseKnown[index] || updateMoonTexture != moon->updateMoonTexture) {
		// Gets the texture name of the current moon phase when it changes rather than reading direct global variables
		// Allows for compatability with other mods that don't directly update the in-game phase values
		const auto moonShaderProperty = skyrim_cast<RE::BSSkyShaderProperty*>(moon->moonMesh->GetGeometryRuntimeData().shaderProperty.get());

		if (!moonShaderProperty || !moonShaderProperty->GetBaseTexture())
			return;
		const auto name = moonShaderProperty->GetBaseTexture()->name.c_str();
		const size_t len = std::strlen(name);
		std::string lower;
		lower.reserve(len);
		for (size_t i = 0; i < len; ++i) {
			lower.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(name[i]))));
		}

		static constexpr std::array<std::pair<std::string_view, RE::Moon::Phases::Phase>, 8> Lookup{
			{ { "full", RE::Moon::Phases::Phase::kFull },
				{ "three_wan", RE::Moon::Phases::Phase::kWaningGibbous },
				{ "half_wan", RE::Moon::Phases::Phase::kWaningQuarter },
				{ "one_wan", RE::Moon::Phases::Phase::kWaningCrescent },
				{ "new", RE::Moon::Phases::Phase::kNewMoon },
				{ "one_wax", RE::Moon::Phases::Phase::kWaxingCrescent },
				{ "half_wax", RE::Moon::Phases::Phase::kWaxingQuarter },
				{ "three_wax", RE::Moon::Phases::Phase::kWaxingGibbous } }
		};

		RE::Moon::Phases::Phase phase = RE::Moon::Phases::Phase::kFull;
		for (auto& [suffix, id] : Lookup) {
			if (lower.find(suffix) != std::string::npos) {
				phase = id;
				break;
			}
		}

		singleton.moonPhases[index] = phase;
		singleton.moonPhaseKnown[index] = true;
	}
}
