#include "VolumetricLighting.h"
#include "AdaptiveBrightness.h"
#include "Menu/SettingsPage.h"
#include "Utils/Game.h"
#include "Utils/RuntimeToggle.h"
#include "Utils/UI.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <utility>

#include "InteriorSun.h"
#include "LocationContext.h"
#include "ReverseZ.h"
#include "ShaderCache.h"
#include "SkySync.h"
#include "State.h"
#include "Utils/RendererContextAccess.h"

namespace
{
	constexpr float kWeatherTransitionEpsilon = 0.001f;
	constexpr int32_t kTextureWidthMin = 32;
	constexpr int32_t kTextureWidthMax = 640;
	constexpr int32_t kTextureHeightMin = 32;
	constexpr int32_t kTextureHeightMax = 640;
	constexpr int32_t kTextureDepthMin = 10;
	constexpr int32_t kTextureDepthMax = 640;

	bool IsImageSpaceReplacementEnabled()
	{
		auto* state = globals::state;
		if (!state)
			return false;

		const int classCount = static_cast<int>(sizeof(state->enabledClasses) / sizeof(state->enabledClasses[0]));
		const int imageSpaceClassIndex = static_cast<int>(RE::BSShader::Type::ImageSpace) - 1;
		if (imageSpaceClassIndex >= 0 && imageSpaceClassIndex < classCount && !state->enabledClasses[imageSpaceClassIndex]) {
			return false;
		}

		return state->enablePShaders;
	}

	bool IsRainWeatherActive(const RE::TESWeather* a_weather, float a_weight)
	{
		return a_weather &&
		       a_weather->precipitationData &&
		       a_weather->data.flags.any(RE::TESWeather::WeatherDataFlag::kRainy) &&
		       a_weight > kWeatherTransitionEpsilon;
	}

	bool IsRainTransitionActive()
	{
		auto* sky = globals::game::sky;
		if (!sky || !sky->precip || sky->mode.get() != RE::Sky::Mode::kFull)
			return false;

		const float currentWeight = std::clamp(sky->currentWeatherPct, 0.0f, 1.0f);
		const float lastWeight = 1.0f - currentWeight;
		return IsRainWeatherActive(sky->currentWeather, currentWeight) ||
		       IsRainWeatherActive(sky->lastWeather, lastWeight);
	}
}

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	VolumetricLighting::TextureSize,
	Width,
	Height,
	Depth);

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	VolumetricLighting::Settings,
	ExteriorEnabled,
	DisableWeatherInteractionDuringRain,
	ExteriorQuality,
	ExteriorCustomSize,
	InteriorEnabled,
	InteriorQuality,
	InteriorCustomSize);

void VolumetricLighting::DrawSettings()
{
	{
		std::scoped_lock lock(settingsMutex);
		SanitizeSettings();
	}
	MenuUI::SettingsPage page("VolumetricLighting", {
														{ "coverage", "Coverage", "Choose where volumetric lighting runs.", "Interior, exterior and rain", true, true, "Choose coverage and quality" },
														{ "quality", "Quality", "Balance volumetric detail and rendering cost.", "Interior and exterior resolution", true, true, nullptr },
													});
	if (!page.Is("coverage") && !page.Is("quality"))
		return;
	std::scoped_lock lock(settingsMutex);
	if (page.Is("coverage")) {
		Util::Widgets::Checkbox("Enable in Exteriors", &settings.ExteriorEnabled);
		Util::AddTooltip("Adds sunbeams and lit haze outdoors. Off removes these outdoor effects. Changes require a restart in VR.");
		Util::Widgets::Checkbox("Enable in Interiors", &settings.InteriorEnabled);
		Util::AddTooltip("Adds beams and lit haze in interiors that support them. Off removes these indoor effects. Changes require a restart in VR.");
		if (globals::game::isVR) {
			const auto rainDisabled = Util::DisableGuard(!settings.ExteriorEnabled);
			Util::Widgets::Checkbox("Disable during rain", &settings.DisableWeatherInteractionDuringRain);
			Util::AddTooltip("On: hides weather-driven sunbeams and lit haze while it rains, then restores them. Off: lets the weather keep these effects.");
			MenuUI::AvailabilityNotice("In VR, changes to interior and exterior coverage require a game restart.");
		}
	}
	if (page.Is("quality")) {
		MenuUI::DetailGrid grid("VolumetricQuality", 2, ImGui::GetFontSize() * 32);
		const Util::Widgets::ControlLayout controls(true);
		grid.Next();
		MenuUI::SectionPanelScope sectionPanels;
		MenuUI::SectionHeading("Exteriors");
		{
			const auto disabled = Util::DisableGuard(!settings.ExteriorEnabled);
			DrawVolumetricLightingSettings(settings.ExteriorQuality, settings.ExteriorCustomSize, false);
		}
		grid.Next();
		MenuUI::SectionHeading("Interiors");
		{
			const auto disabled = Util::DisableGuard(!settings.InteriorEnabled);
			DrawVolumetricLightingSettings(settings.InteriorQuality, settings.InteriorCustomSize, true);
		}
	}
}

void VolumetricLighting::DrawPerformanceSettings(bool a_advanced)
{
	std::scoped_lock lock(settingsMutex);
	SanitizeSettings();

	auto drawVRRestartHint = [] {
		if (!globals::game::isVR) {
			return;
		}

		ImGui::SameLine();
		ImGui::TextDisabled("(VR restart required)");
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::TextUnformatted("In VR, this change needs a restart before it fully applies.");
		}
	};

	auto drawQuality = [&](const char* label, int32_t& quality, TextureSize& customSize, bool isInterior) {
		quality = ClampQualityIndex(quality);
		Util::Widgets::Combo(label, &quality, QualityNames, static_cast<int>(Quality::Count));

		if (!a_advanced || static_cast<Quality>(quality) != Quality::Custom) {
			return;
		}

		auto& [Width, Height, Depth] = FetchCurrentSizeInUnits(isInterior);
		if (Util::Widgets::SliderInt(isInterior ? "Interior Width" : "Exterior Width", &Width, 1, 20, FromUnits(Width, 32), ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_NoInput)) {
			customSize.Width = Width * 32;
		}
		if (Util::Widgets::SliderInt(isInterior ? "Interior Height" : "Exterior Height", &Height, 1, 20, FromUnits(Height, 32), ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_NoInput)) {
			customSize.Height = Height * 32;
		}
		if (Util::Widgets::SliderInt(isInterior ? "Interior Depth" : "Exterior Depth", &Depth, 1, 64, FromUnits(Depth, 10), ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_NoInput)) {
			customSize.Depth = Depth * 10;
		}
	};

	Util::Widgets::Checkbox("Enable in Exteriors", &settings.ExteriorEnabled);
	drawVRRestartHint();
	{
		const auto exteriorDisabled = Util::DisableGuard(!settings.ExteriorEnabled);
		drawQuality("Exterior Quality", settings.ExteriorQuality, settings.ExteriorCustomSize, false);
	}

	Util::Widgets::Checkbox("Enable in Interiors", &settings.InteriorEnabled);
	drawVRRestartHint();
	{
		const auto interiorDisabled = Util::DisableGuard(!settings.InteriorEnabled);
		drawQuality("Interior Quality", settings.InteriorQuality, settings.InteriorCustomSize, true);
	}

	if (REL::Module::IsVR()) {
		const auto rainDisabled = Util::DisableGuard(!settings.ExteriorEnabled);
		Util::Widgets::Checkbox("Disable Weather-Driven Volumetric Lighting During Rain", &settings.DisableWeatherInteractionDuringRain);
	}
}

json VolumetricLighting::CapturePerformanceSettingsState() const
{
	std::scoped_lock lock(settingsMutex);
	return settings;
}

void VolumetricLighting::DrawVolumetricLightingSettings(int32_t& quality, TextureSize& customSize, const bool isInterior)
{
	quality = ClampQualityIndex(quality);
	auto& [Width, Height, Depth] = FetchCurrentSizeInUnits(isInterior);

	Util::Widgets::Combo(isInterior ? "Interior Quality" : "Exterior Quality", &quality, QualityNames, static_cast<int>(Quality::Count));

	const bool isCustomQuality = static_cast<Quality>(quality) == Quality::Custom;
	if (!isCustomQuality)
		ImGui::BeginDisabled();

	if (Util::Widgets::SliderInt(isInterior ? "Interior Width" : "Exterior Width", &Width, 1, 20, FromUnits(Width, 32), ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_NoInput)) {
		customSize.Width = Width * 32;
	}

	if (Util::Widgets::SliderInt(isInterior ? "Interior Height" : "Exterior Height", &Height, 1, 20, FromUnits(Height, 32), ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_NoInput)) {
		customSize.Height = Height * 32;
	}

	if (Util::Widgets::SliderInt(isInterior ? "Interior Depth" : "Exterior Depth", &Depth, 1, 64, FromUnits(Depth, 10), ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_NoInput)) {
		customSize.Depth = Depth * 10;
	}

	if (!isCustomQuality)
		ImGui::EndDisabled();
}

inline const char* VolumetricLighting::FromUnits(const int32_t value, const int32_t unitScale)
{
	static std::string s;
	s = std::to_string(value * unitScale);
	return s.c_str();
}

VolumetricLighting::TextureSize& VolumetricLighting::FetchCurrentSizeInUnits(const bool interior)
{
	auto& size = interior ? interiorSizeInUnits : exteriorSizeInUnits;
	if (interior) {
		const int32_t quality = ClampQualityIndex(settings.InteriorQuality);
		switch (static_cast<Quality>(quality)) {
		case Quality::Low:
			size = *gVolumetricLightingSizeLow;
			break;
		case Quality::Medium:
			size = *gVolumetricLightingSizeMedium;
			break;
		case Quality::High:
			size = defaultSizeHigh;
			break;
		case Quality::Custom:
			size = settings.InteriorCustomSize;
			break;
		default:
			break;
		}
	} else {
		const int32_t quality = ClampQualityIndex(settings.ExteriorQuality);
		switch (static_cast<Quality>(quality)) {
		case Quality::Low:
			size = *gVolumetricLightingSizeLow;
			break;
		case Quality::Medium:
			size = *gVolumetricLightingSizeMedium;
			break;
		case Quality::High:
			size = defaultSizeHigh;
			break;
		case Quality::Custom:
			size = settings.ExteriorCustomSize;
			break;
		default:
			break;
		}
	}

	size.Height /= 32;
	size.Width /= 32;
	size.Depth /= 10;

	return size;
}

void VolumetricLighting::LoadSettings(json& o_json)
{
	std::scoped_lock lock(settingsMutex);
	if (!o_json.is_object()) {
		settings = {};
		SanitizeSettings();
		return;
	}

	settings = o_json;
	if (!REL::Module::IsVR()) {
		settings.DisableWeatherInteractionDuringRain = false;
	}

	SanitizeSettings();
}

void VolumetricLighting::SaveSettings(json& o_json)
{
	std::scoped_lock lock(settingsMutex);
	SanitizeSettings();
	o_json = settings;
	if (!REL::Module::IsVR()) {
		o_json.erase("DisableWeatherInteractionDuringRain");
	}
}

void VolumetricLighting::RestoreDefaultSettings()
{
	std::scoped_lock lock(settingsMutex);
	settings = {};
	SanitizeSettings();
}

int32_t VolumetricLighting::ClampQualityIndex(int32_t quality)
{
	return std::clamp(quality, static_cast<int32_t>(Quality::Low), static_cast<int32_t>(Quality::Custom));
}

VolumetricLighting::TextureSize VolumetricLighting::ClampTextureSize(const TextureSize& size)
{
	return {
		.Width = std::clamp(size.Width, kTextureWidthMin, kTextureWidthMax),
		.Height = std::clamp(size.Height, kTextureHeightMin, kTextureHeightMax),
		.Depth = std::clamp(size.Depth, kTextureDepthMin, kTextureDepthMax),
	};
}

void VolumetricLighting::SanitizeSettings()
{
	settings.ExteriorQuality = ClampQualityIndex(settings.ExteriorQuality);
	settings.InteriorQuality = ClampQualityIndex(settings.InteriorQuality);
	settings.ExteriorCustomSize = ClampTextureSize(settings.ExteriorCustomSize);
	settings.InteriorCustomSize = ClampTextureSize(settings.InteriorCustomSize);
}

bool VolumetricLighting::IsExteriorEnabled() const
{
	std::scoped_lock lock(settingsMutex);
	return settings.ExteriorEnabled;
}

bool VolumetricLighting::TryGetActiveGodrayProfile(GodrayProfile& profile) const
{
	bool interior;
	{
		std::scoped_lock lock(settingsMutex);
		if (!initialised || !runtimeEnabled)
			return false;
		interior = inInterior;
	}
	profile = globals::features::adaptiveBrightness.GetEffectiveGodrayProfile(interior);
	return true;
}

VolumetricLighting::GodrayProfile VolumetricLighting::GetRuntimeGodrayProfile() const
{
	GodrayProfile profile{};
	if (!loaded || !IsImageSpaceReplacementEnabled() || !TryGetActiveGodrayProfile(profile))
		return profile;
	return profile;
}

bool VolumetricLighting::IsPerformanceToggleEnabled() const
{
	std::scoped_lock lock(settingsMutex);
	return inInterior ? settings.InteriorEnabled : settings.ExteriorEnabled;
}

bool VolumetricLighting::IsPerformanceCostMeasurementEnabled() const
{
	std::scoped_lock lock(settingsMutex);
	return initialised && runtimeEnabled;
}

void VolumetricLighting::SetPerformanceToggleEnabled(bool a_enabled)
{
	std::scoped_lock lock(settingsMutex);
	(inInterior ? settings.InteriorEnabled : settings.ExteriorEnabled) = a_enabled;
}

void VolumetricLighting::SetPerformanceCostMeasurementEnabled(bool a_enabled)
{
	std::scoped_lock lock(settingsMutex);
	const Settings defaults{};
	if (inInterior) {
		settings.InteriorEnabled = a_enabled;
		if (a_enabled) {
			settings.InteriorQuality = defaults.InteriorQuality;
			settings.InteriorCustomSize = defaults.InteriorCustomSize;
		}
	} else {
		settings.ExteriorEnabled = a_enabled;
		if (a_enabled) {
			settings.ExteriorQuality = defaults.ExteriorQuality;
			settings.ExteriorCustomSize = defaults.ExteriorCustomSize;
		}
	}

	SanitizeSettings();
}

json VolumetricLighting::CapturePerformanceCostMeasurementState() const
{
	std::scoped_lock lock(settingsMutex);
	return settings;
}

void VolumetricLighting::RestorePerformanceCostMeasurementState(const json& a_state)
{
	std::scoped_lock lock(settingsMutex);
	if (!a_state.is_object())
		return;

	settings = a_state.get<Settings>();
	SanitizeSettings();
}

void VolumetricLighting::SetExteriorEnabled(bool enabled)
{
	std::scoped_lock lock(settingsMutex);
	settings.ExteriorEnabled = enabled;
}

void VolumetricLighting::RequestRuntimeReset()
{
	runtimeResetRequested.store(true, std::memory_order_release);
}

bool VolumetricLighting::IsRuntimeTransitionBlocked() const
{
	const auto* state = globals::state;
	return Util::IsRuntimeToggleBlocked(state);
}

bool VolumetricLighting::IsPerformanceCostMeasurementReady() const
{
	std::scoped_lock lock(settingsMutex);
	return runtimeReady.load(std::memory_order_acquire) && !runtimeResetRequested.load(std::memory_order_acquire) &&
	       settings == runtimeSettings && !IsRuntimeTransitionBlocked();
}

void VolumetricLighting::PostPostLoad()
{
	std::scoped_lock lock(settingsMutex);
	enabledAtBoot = settings.ExteriorEnabled || settings.InteriorEnabled;
	if (REL::Module::IsVR()) {
		if (settings.ExteriorEnabled || settings.InteriorEnabled) {
			EnableBooleanSettings(hiddenVREnableSettings, GetName());
			const bool weatherInteractionEnabled = !(settings.DisableWeatherInteractionDuringRain && IsRainTransitionActive());
			SetBooleanSettings(hiddenVRWeatherUpdateSettings, GetName(), weatherInteractionEnabled);
		}
		auto address = REL::RelocationID(100475, 0).address() + 0x45b;  // AE not needed, VR only hook
		logger::info("[{}] Hooking CopyResource at {:x}", GetName(), address);
		REL::safe_fill(address, REL::NOP, 7);
		stl::write_thunk_call<CopyResource>(address);

		// Skip volumetric lighting rendering
		REL::safe_write(REL::RelocationID(35560, 0).address() + REL::Relocate(0x254, 0), &REL::JMP8, 1);
		// Move it to render after depth to ensure camera matches rest of scene
		stl::write_thunk_call<RenderDepth>(REL::RelocationID(35560, 0).address() + REL::Relocate(0x2EE, 0));
	}

	stl::write_thunk_call<ApplyVolumetricLighting_VolumetricLightingDescriptor_Get>(REL::RelocationID(100475, 107193).address() + 0x354);

	gVolumetricLightingSizeLow = reinterpret_cast<TextureSize*>(REL::RelocationID(527970, 414916).address());
	gVolumetricLightingSizeMedium = reinterpret_cast<TextureSize*>(REL::RelocationID(527973, 414919).address());
	gVolumetricLightingSizeHigh = reinterpret_cast<TextureSize*>(REL::RelocationID(527976, 414922).address());
	defaultSizeHigh = *gVolumetricLightingSizeHigh;

	// Ensure the VL raymarch compute shader is only dispatched once, rather than once for every level of depth
	// The updated raymarch shader iterates through the depth now instead
	// Skip the first call, the second call has read/write texture setup in the correct order
	REL::safe_fill(REL::RelocationID(100309, 107023).address() + REL::Relocate(0xA4, 0x406), REL::NOP, 3);
	// Exit the loop after the first iteration
	REL::safe_fill(REL::RelocationID(100309, 107023).address() + REL::Relocate(0x147, 0x4A9), REL::NOP, 6);
}

void VolumetricLighting::SetupResources()
{
	RequestRuntimeReset();
	vlDataCB = new ConstantBuffer(ConstantBufferDesc<VLData>(), "VolumetricLighting::Dimensions");
}

void VolumetricLighting::GenerateShaderPermutations(RE::BSShader* shader)
{
	if (shader->shaderType != RE::BSShader::Type::ImageSpace ||
		!shader->fxpFilename ||
		std::string_view(shader->fxpFilename) != "ISVolumetricLighting")
		return;
	auto* cache = globals::shaderCache;
	if (cache->backgroundCompilation.load(std::memory_order_relaxed))
		return;
	// These wrappers own stable compile identities before native compute dispatch begins.
	for (auto* compute : { GetOrCreateGenerateCS(nullptr), GetOrCreateRaymarchCS(nullptr), GetOrCreateBlurHCS(nullptr), GetOrCreateBlurVCS(nullptr) })
		if (compute)
			cache->GetComputeShader(*compute, 0, SIE::ShaderCache::ComputeShaderLookup::Precompile);
}

void VolumetricLighting::UpdateBlurDimensions()
{
	blurDimensionsValid = false;
	if (!globals::state || !globals::game::graphicsState || !vlDataCB ||
		!globals::game::cameraNear || !globals::game::cameraFar)
		return;

	const auto fullSize = globals::state->screenSize;
	const auto renderSize = Util::ConvertToDynamic(fullSize);
	const float minimumWidth = globals::game::isVR ? 2.0f : 1.0f;
	const auto validDimension = [](float size, float minimum, float maximum) {
		return std::isfinite(size) && size >= minimum && size <= maximum;
	};
	if (!validDimension(fullSize.x, minimumWidth, D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION) ||
		!validDimension(fullSize.y, 1.0f, D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION) ||
		!validDimension(renderSize.x, minimumWidth, fullSize.x) ||
		!validDimension(renderSize.y, 1.0f, fullSize.y)) {
		return;
	}

	const auto cameraData = Util::GetCameraData();
	if (!std::isfinite(cameraData.x) || !std::isfinite(cameraData.y) || !std::isfinite(cameraData.w) ||
		cameraData.y <= 0.0f || cameraData.x <= cameraData.y || cameraData.w <= 0.0f) {
		return;
	}

	// Dynamic bounds live in the constant buffer, not the cached shader wrapper.
	vlData.screenX = static_cast<int32_t>(renderSize.x);
	vlData.screenY = static_cast<int32_t>(renderSize.y);
	vlData.screenXMin1 = vlData.screenX - 1;
	vlData.screenYMin1 = vlData.screenY - 1;
	vlData.eyeWidth = globals::game::isVR ? vlData.screenX / 2 : vlData.screenX;
	const int32_t maximumEyeWidth = globals::game::isVR ? vlData.screenX - vlData.eyeWidth : vlData.screenX;
	vlData.horizontalGroupsPerEye =
		(maximumEyeWidth + BlurThreadGroupSizeX - BlurWindow * 2u - 1u) / (BlurThreadGroupSizeX - BlurWindow * 2u);
	vlData.cameraData = cameraData;
	vlDataCB->Update(vlData);
	blurDimensionsValid = true;
}

void VolumetricLighting::EarlyPrepass()
{
	auto* state = globals::state;
	if (!state || !runtimeController.BeginFrame(state->frameCount))
		return;

	runtimeReady.store(false, std::memory_order_release);
	blurDimensionsValid = false;
	Util::RendererOwnership ownership(Util::GetRendererContextLock(globals::game::renderer, globals::d3d::context));
	if (!ownership)
		return;
	// Deferred toggles must not interrupt the active frame's blur bounds.
	UpdateBlurDimensions();
	if (IsRuntimeTransitionBlocked())
		return;

	auto* tes = globals::game::tes;
	auto* player = RE::PlayerCharacter::GetSingleton();
	auto* cell = player ? player->GetParentCell() : nullptr;
	if (!LocationContext::HasAttachedCell(tes, cell) || !gVolumetricLightingSizeHigh || !globals::game::bEnableVolumetricLighting)
		return;
	const bool currentlyInInterior = cell->IsInteriorCell();

	Settings requested;
	{
		std::scoped_lock lock(settingsMutex);
		SanitizeSettings();
		requested = settings;
	}
	const bool interiorWithSun = globals::features::interiorSun.IsEnabled() && InteriorSun::IsInteriorWithSun(cell);
	const bool enabled = (!globals::game::isVR || enabledAtBoot) &&
	                     LocationContext::AllowsEnabledLocations(requested.InteriorEnabled && interiorWithSun, requested.ExteriorEnabled, currentlyInInterior);
	const bool suppressRain = globals::game::isVR && requested.DisableWeatherInteractionDuringRain && !currentlyInInterior && IsRainTransitionActive();
	const int32_t quality = LocationContext::SelectInteriorExterior(currentlyInInterior, requested.InteriorQuality, requested.ExteriorQuality);
	const auto size = static_cast<Quality>(quality) == Quality::Custom ?
	                      LocationContext::SelectInteriorExterior(currentlyInInterior, requested.InteriorCustomSize, requested.ExteriorCustomSize) :
	                      defaultSizeHigh;
	const VolumetricLightingRuntime::Target target{ enabled, enabled && !suppressRain, std::min(quality, 2), { size.Width, size.Height, size.Depth } };
	const bool reset = runtimeResetRequested.exchange(false, std::memory_order_acq_rel);
	const auto changes = runtimeController.Plan(target, reset);
	ApplyRuntimeTarget(target, changes);
	runtimeController.Commit(target);
	{
		std::scoped_lock lock(settingsMutex);
		runtimeSettings = requested;
		initialised = true;
		inInterior = currentlyInInterior;
		runtimeEnabled = enabled;
		runtimeReady.store(true, std::memory_order_release);
	}
}

void VolumetricLighting::ApplyRuntimeTarget(const VolumetricLightingRuntime::Target& target, const VolumetricLightingRuntime::Changes& changes)
{
	// The early prepass owns the renderer throughout this engine-state transaction.
	if (changes.flags) {
		if (globals::game::isVR) {
			SetBooleanSettings(hiddenVREnableSettings, GetName(), target.enabled);
			SetBooleanSettings(hiddenVRWeatherUpdateSettings, GetName(), target.weatherEnabled);
		} else {
			*globals::game::bEnableVolumetricLighting = target.enabled;
		}
	}
	if (changes.quality) {
		*gVolumetricLightingSizeHigh = { target.highQualitySize[0], target.highQualitySize[1], target.highQualitySize[2] };
		SetVLQuality(GetVLDescriptor(), target.quality);
	}
	if (changes.clearHistory)
		ClearVolumetricLightingTargets();
}

bool VolumetricLighting::IsDepthDispatchRejected() const
{
	return globals::features::reverseZ.IsActive() && depthDispatchRejected;
}

bool VolumetricLighting::AdmitDepthDispatch(bool replacementAvailable, bool beginsGeneration)
{
	if (!globals::features::reverseZ.IsActive())
		return true;

	const auto* state = globals::state;
	const uint32_t frame = state ? state->frameCount : 0;
	if (replacementAvailable && state &&
		(!depthDispatchRejected || (beginsGeneration && frame != depthDispatchRejectedFrame))) {
		if (depthDispatchRejected)
			ClearVolumetricLightingTargets();
		depthDispatchRejected = false;
		return true;
	}

	ClearVolumetricLightingTargets(depthDispatchRejected && !beginsGeneration);
	if (!depthDispatchRejected || beginsGeneration)
		depthDispatchRejectedFrame = frame;
	depthDispatchRejected = true;
	if (!depthDispatchWarningLogged) {
		logger::warn("Reverse Z volumetric lighting suppressed: a compatible compute pass is unavailable; retrying on the next density generation");
		depthDispatchWarningLogged = true;
	}
	return false;
}

void VolumetricLighting::ClearVolumetricLightingTargets(bool reuseClearedTargets)
{
	auto* context = globals::d3d::context;
	auto* renderer = globals::game::renderer;
	if (!context || !renderer) {
		return;
	}

	const auto* state = globals::state;
	const uint64_t generation = state ? state->GetRenderTargetResourcePublicationGeneration() : 0;
	// Recreated targets may reuse COM addresses; only a completed publication permits reuse.
	const bool reuse = reuseClearedTargets && state && depthTargetsClearedFrame == state->frameCount &&
	                   generation && generation == depthTargetsClearedGeneration &&
	                   generation == state->GetCompletedRenderTargetResourcePublicationGeneration();
	depthTargetsClearedFrame = state ? std::optional{ state->frameCount } : std::nullopt;
	depthTargetsClearedGeneration = generation;
	const float clearColor[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
	size_t viewIndex = 0;
	auto clearRT = [&](RE::RENDER_TARGET index) {
		auto& target = renderer->GetRuntimeData().renderTargets[index];
		auto& previousRTV = depthClearedViews[viewIndex++];
		auto& previousUAV = depthClearedViews[viewIndex++];
		const bool unchanged = reuse && previousRTV == REX::W32::AsReal(target.RTV) && previousUAV == REX::W32::AsReal(target.UAV);
		previousRTV = REX::W32::AsReal(target.RTV);
		previousUAV = REX::W32::AsReal(target.UAV);
		if (unchanged)
			return;
		if (REX::W32::AsReal(target.RTV)) {
			context->ClearRenderTargetView(REX::W32::AsReal(target.RTV), clearColor);
		}
		if (REX::W32::AsReal(target.UAV)) {
			context->ClearUnorderedAccessViewFloat(REX::W32::AsReal(target.UAV), clearColor);
		}
	};

	constexpr std::array targets{
		RE::RENDER_TARGETS::kIMAGESPACE_VOLUMETRIC_LIGHTING,
		RE::RENDER_TARGETS::kIMAGESPACE_VOLUMETRIC_LIGHTING_PREVIOUS,
		RE::RENDER_TARGETS::kIMAGESPACE_VOLUMETRIC_LIGHTING_COPY,
		RE::RENDER_TARGETS::kVOLUMETRIC_LIGHTING_HALF_RES,
		RE::RENDER_TARGETS::kVOLUMETRIC_LIGHTING_BLUR_HALF_RES,
		RE::RENDER_TARGETS::kVOLUMETRIC_LIGHTING_QUARTER_RES,
		RE::RENDER_TARGETS::kVOLUMETRIC_LIGHTING_BLUR_QUARTER_RES
	};
	static_assert(targets.size() * 2 == std::tuple_size_v<decltype(depthClearedViews)>);
	for (const auto target : targets)
		clearRT(target);
}

VolumetricLighting::VolumetricLightingDescriptor& VolumetricLighting::GetVLDescriptor()
{
	using func_t = decltype(&VolumetricLighting::GetVLDescriptor);
	static REL::Relocation<func_t> func{ REL::RelocationID(100297, 107014) };
	return func();
}

void VolumetricLighting::SetVLQuality(VolumetricLightingDescriptor& descriptor, const uint32_t quality)
{
	using func_t = decltype(&VolumetricLighting::SetVLQuality);
	static REL::Relocation<func_t> func{ REL::RelocationID(100299, 107016).address() };
	func(descriptor, std::clamp<uint32_t>(quality, 0, 2));
}

void VolumetricLighting::RenderVolumetricLighting(VolumetricLightingDescriptor* descriptor, RE::NiCamera* camera, bool flag)
{
	using func_t = decltype(&VolumetricLighting::RenderVolumetricLighting);
	static REL::Relocation<func_t> func{ REL::RelocationID(100306, 0) };
	func(descriptor, camera, flag);
}

void VolumetricLighting::RenderDepth::thunk()
{
	func();
	if (globals::game::bEnableVolumetricLighting && *globals::game::bEnableVolumetricLighting)
		RenderVolumetricLighting(&GetVLDescriptor(), RE::Main::WorldRootCamera(), false);
}

VolumetricLighting::VolumetricLightingDescriptor* VolumetricLighting::ApplyVolumetricLighting_VolumetricLightingDescriptor_Get::thunk()
{
	auto* descriptor = func();
	if (!descriptor)
		return nullptr;

	auto& feature = globals::features::volumetricLighting;
	if (!IsImageSpaceReplacementEnabled()) {
		return descriptor;
	}

	const float intensityScale = globals::features::skySync.GetVolumetricLightingIntensityFactor();
	if (VolumetricLightingTuning::IsNear(intensityScale, 1.0f))
		return descriptor;

	feature.runtimeDescriptor = *descriptor;
	auto& runtimeDescriptor = feature.runtimeDescriptor;
	runtimeDescriptor.intensity *= intensityScale;

	return std::addressof(runtimeDescriptor);
}

RE::BSImagespaceShader* VolumetricLighting::GetOrCreateShader(ComputeShaderWrapper& wrapper,
	const char* name, const char* fileName, RE::BSComputeShader* computeShader)
{
	if (!wrapper.shader) {
		auto* shader = RE::BSImagespaceShader::Create();
		if (!shader) {
			if (!std::exchange(wrapper.allocationFailureLogged, true))
				logger::error("Failed to allocate volumetric shader wrapper {}", name);
			return nullptr;
		}
		shader->shaderType = RE::BSShader::Type::ImageSpace;
		shader->fxpFilename = fileName;
		shader->name = name;
		shader->originalShaderName = fileName;
		shader->isComputeShader = true;
		wrapper.allocationFailureLogged = false;
		wrapper.shader = shader;
	}
	if (computeShader)
		wrapper.shader->computeShader = computeShader;
	return wrapper.shader;
}

RE::BSImagespaceShader* VolumetricLighting::GetOrCreateGenerateCS(RE::BSComputeShader* computeShader)
{
	return GetOrCreateShader(generateCS, "BSImagespaceShaderVolumetricLightingGenerateCS", "ISVolumetricLightingGenerateCS", computeShader);
}

RE::BSImagespaceShader* VolumetricLighting::GetOrCreateRaymarchCS(RE::BSComputeShader* computeShader)
{
	return GetOrCreateShader(raymarchCS, "BSImagespaceShaderVolumetricLightingRaymarchCS", "ISVolumetricLightingRaymarchCS", computeShader);
}

RE::BSImagespaceShader* VolumetricLighting::GetOrCreateBlurHCS(RE::BSComputeShader* computeShader)
{
	return GetOrCreateShader(blurHCS, "BSImagespaceShaderVolumetricLightingBlurHCS", "ISVolumetricLightingBlurHCS", computeShader);
}

RE::BSImagespaceShader* VolumetricLighting::GetOrCreateBlurVCS(RE::BSComputeShader* computeShader)
{
	return GetOrCreateShader(blurVCS, "BSImagespaceShaderVolumetricLightingBlurVCS", "ISVolumetricLightingBlurVCS", computeShader);
}

void VolumetricLighting::SetDimensionsCB() const
{
	auto cb = vlDataCB->CB();
	globals::d3d::context->CSSetConstantBuffers(1, 1, &cb);
}

void VolumetricLighting::SetGroupCountsHCS(uint32_t& threadGroupCountX, uint32_t& threadGroupCountY) const
{
	threadGroupCountX = vlData.horizontalGroupsPerEye * (globals::game::isVR ? 2u : 1u);
	threadGroupCountY = static_cast<uint32_t>(vlData.screenY);
}

void VolumetricLighting::SetGroupCountsVCS(uint32_t& threadGroupCountX, uint32_t& threadGroupCountY) const
{
	threadGroupCountX = static_cast<uint32_t>(vlData.screenX);
	threadGroupCountY = (vlData.screenY + BlurThreadGroupSizeY - BlurWindow * 2u - 1u) / (BlurThreadGroupSizeY - BlurWindow * 2u);
}

void VolumetricLighting::CopyResource::thunk(ID3D11DeviceContext* a_this, ID3D11Resource* a_renderTarget, ID3D11Resource* a_renderTargetSource)
{
	// In VR with dynamic resolution enabled, there's a bug with the depth stencil.
	// The depth stencil passed to IsFullScreenVR is scaled down incorrectly.
	// The fix is to stop a CopyResource from replacing kMAIN_COPY with kMAIN after
	// ISApplyVolumetricLighting because it clobbers a properly scaled kMAIN_COPY.
	// The kMAIN_COPY does not appear to be used in the remaining frame after
	// ISApplyVolumetricLighting except for IsFullScreenVR.
	// But, the copy might have to be done manually later after IsFullScreenVR if
	// used in the next frame.

	if (!(Util::IsDynamicResolution() && globals::game::bEnableVolumetricLighting && *globals::game::bEnableVolumetricLighting)) {
		a_this->CopyResource(a_renderTarget, a_renderTargetSource);
	}
}
