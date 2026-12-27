#include "ScreenSpaceGI.h"
#include "Menu/FeaturePresets.h"
#include "Menu/SettingsPage.h"

#include <DirectXTex.h>
#include <algorithm>
#include <cmath>
#include <d3d11_1.h>
#include <set>
#include <tuple>

#include "Deferred.h"
#include "FoveatedCommon.h"
#include "Globals.h"
#include "GpuPass.h"
#include "LocationContext.h"
#include "Profiler.h"
#include "ReverseZ.h"
#include "ShaderCache.h"
#include "State.h"
#include "Upscaling.h"
#include "Util.h"
#include "Utils/D3D.h"
#include "Utils/ProjectionMath.h"
#include "Utils/RenderExtent.h"
#include "Utils/ShaderDefines.h"
#include "Utils/UI.h"

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	ScreenSpaceGI::Settings,
	Enabled,
	EnableGI,
	EnableExperimentalSpecularGI,
	EnableVanillaSSAO,
	AOInteriorsOnly,
	ILInteriorsOnly,
	NumSlices,
	NumSteps,
	EnableAdaptiveSampling,
	ResolutionMode,
	ResourceProfile,
	VRCullDistance,
	EnableFoveated,
	ExperimentalOCUEffectFoveation,
	EnableStereoSync,
	UseStereoReproject,
	MinScreenRadius,
	AORadius,
	GIRadius,
	Thickness,
	DepthFadeRange,
	GISaturation,
	GIDistanceCompensation,
	AOPower,
	GIStrength,
	EnableTemporalDenoiser,
	EnableBlur,
	DepthDisocclusion,
	NormalDisocclusion,
	MaxAccumFrames,
	BlurRadius,
	DistanceNormalisation)

namespace
{
	constexpr float kVRCullDistanceMin = 0.0f;
	constexpr float kVRCullDistanceMax = 40960.0f;
	constexpr int kResolutionModeMin = 0;
	constexpr int kResolutionModeMax = 2;
	constexpr int kNumSlicesMin = 1;
	constexpr int kNumSlicesMax = 10;
	constexpr int kNumStepsMin = 1;
	constexpr int kNumStepsMax = 20;

	class ScopedOCUEffectBuffer
	{
	public:
		ScopedOCUEffectBuffer(ID3D11DeviceContext* a_context, ID3D11Buffer* a_buffer) : context(a_buffer ? a_context : nullptr)
		{
			if (context) {
				if (SUCCEEDED(context->QueryInterface(__uuidof(ID3D11DeviceContext1), context1.put_void())))
					context1->CSGetConstantBuffers1(10, 1, previous.put(), &firstConstant, &numConstants);
				else
					context->CSGetConstantBuffers(10, 1, previous.put());
				context->CSSetConstantBuffers(10, 1, &a_buffer);
			}
		}
		~ScopedOCUEffectBuffer()
		{
			if (context) {
				auto buffer = previous.get();
				if (context1)
					context1->CSSetConstantBuffers1(10, 1, &buffer, &firstConstant, &numConstants);
				else
					context->CSSetConstantBuffers(10, 1, &buffer);
			}
		}
		ScopedOCUEffectBuffer(const ScopedOCUEffectBuffer&) = delete;
		ScopedOCUEffectBuffer& operator=(const ScopedOCUEffectBuffer&) = delete;

	private:
		ID3D11DeviceContext* context;
		winrt::com_ptr<ID3D11DeviceContext1> context1;
		winrt::com_ptr<ID3D11Buffer> previous;
		UINT firstConstant = 0;
		UINT numConstants = 0;
	};

	float ClampVRCullDistance(float a_distance)
	{
		return std::clamp(a_distance, kVRCullDistanceMin, kVRCullDistanceMax);
	}

	int ClampResolutionMode(int a_resolutionMode)
	{
		return std::clamp(a_resolutionMode, kResolutionModeMin, kResolutionModeMax);
	}

	int ClampResourceProfile(int a_profile)
	{
		return std::clamp(a_profile, ScreenSpaceGI::kResourceProfileFullGI, ScreenSpaceGI::kResourceProfileAOOnly);
	}

	void ClearScreenSpaceGIProfilerTimers()
	{
		if (globals::profiler) {
			globals::profiler->ClearTimersForFeature("ScreenSpaceGI");
		}
	}

	void ClearScreenSpaceGIProfilerTimersIfDisabled(bool a_wasEnabled, const ScreenSpaceGI::Settings& a_settings)
	{
		if (a_wasEnabled && !a_settings.Enabled) {
			ClearScreenSpaceGIProfilerTimers();
		}
	}

	bool DrawScreenSpaceGIEnabledCheckbox(ScreenSpaceGI& feature)
	{
		bool enabled = feature.IsEnabledRequested();
		if (!Util::Widgets::Checkbox("Enabled", &enabled))
			return false;
		feature.SetEnabled(enabled);
		return true;
	}

	ScreenSpaceGIFoveation::Status ResolveSharedMaskStatus(const ScreenSpaceGI::Settings& a_settings, bool a_featureActive = true)
	{
		auto status = ScreenSpaceGIFoveation::Resolve(a_settings, REL::Module::IsVR(), true, a_featureActive);
		// Avoid constructing an upscaling profile for incompatible processing settings.
		if (status.IsAvailable() && !globals::features::upscaling.IsSharedFoveatedMaskActive())
			status.blockReason = ScreenSpaceGIFoveation::BlockReason::SharedMaskInactive;
		return status;
	}

	bool IsRuntimeFoveatedActive(const ScreenSpaceGI::Settings& a_settings)
	{
		return a_settings.EnableFoveated && ResolveSharedMaskStatus(a_settings).IsActive();
	}

	uint32_t QuantizeCenterOffset(float a_value)
	{
		return static_cast<uint32_t>(std::lround((a_value + 1.0f) * 10000.0f));
	}

	float GetUpscalingActiveSharedMaskScale()
	{
		return globals::features::upscaling.GetActiveFoveatedSharedVisibleScale();
	}

	float GetSharedUpscalingCenterMaskFeather()
	{
		return globals::features::upscaling.GetActiveUpscalingFoveatedProfile().sharedVisibleFeather;
	}

	float GetSharedUpscalingCenterMaskHorizontalScale()
	{
		return globals::features::upscaling.GetActiveFoveatedCenterHorizontalScale();
	}

	float ResolveFoveatedSharedMaskScale(const ScreenSpaceGI::Settings& a_settings)
	{
		if (!IsRuntimeFoveatedActive(a_settings))
			return 0.0f;

		return GetUpscalingActiveSharedMaskScale();
	}

	std::array<float2, 2> GetSharedUpscalingMaskOffsetsForSsgi()
	{
		return globals::features::upscaling.GetActiveResolvedFoveatedMaskCenterOffsets();
	}

	void SyncResolvedSharedMaskScale(ScreenSpaceGI::Settings& a_settings)
	{
		a_settings.CenterFullResMaskScale = ResolveFoveatedSharedMaskScale(a_settings);
	}

	void ResetVRSpecificSettings(ScreenSpaceGI::Settings& a_settings)
	{
		const ScreenSpaceGI::Settings defaults{};
		a_settings.VRCullDistance = defaults.VRCullDistance;
		a_settings.CenterFullResMaskScale = defaults.CenterFullResMaskScale;
		a_settings.EnableFoveated = defaults.EnableFoveated;
		a_settings.ExperimentalOCUEffectFoveation = defaults.ExperimentalOCUEffectFoveation;
		a_settings.EnableStereoSync = defaults.EnableStereoSync;
		a_settings.UseStereoReproject = defaults.UseStereoReproject;
	}

	void StripVRSpecificSettings(json& o_json)
	{
		o_json.erase("VRCullDistance");
		o_json.erase("CenterFullResMaskScale");
		o_json.erase("EnableFoveated");
		o_json.erase("ExperimentalOCUEffectFoveation");
		o_json.erase("EnableStereoSync");
		o_json.erase("UseStereoReproject");
	}

	void DisableGIEffects(ScreenSpaceGI::Settings& a_settings)
	{
		a_settings.EnableGI = false;
		a_settings.EnableExperimentalSpecularGI = false;
	}

	bool ApproximatelyEqual(float a_lhs, float a_rhs)
	{
		return std::abs(a_lhs - a_rhs) <= 0.001f;
	}

	void ApplyAOOnlyPreset(ScreenSpaceGI::Settings& a_settings)
	{
		a_settings.EnableAdaptiveSampling = true;
		a_settings.ExperimentalOCUEffectFoveation = false;
		a_settings.NumSlices = 3;
		a_settings.NumSteps = 6;
		a_settings.ResolutionMode = 0;
		a_settings.CenterFullResMaskScale = 0.0f;
		a_settings.VRCullDistance = 1500.0f;
		a_settings.AOPower = 1.8f;
		a_settings.EnableBlur = false;
		a_settings.EnableTemporalDenoiser = false;
		DisableGIEffects(a_settings);
	}

	void ApplyAOGIPreset(ScreenSpaceGI::Settings& a_settings)
	{
		ApplyAOOnlyPreset(a_settings);
		a_settings.NumSlices = 4;
		a_settings.ResourceProfile = ScreenSpaceGI::kResourceProfileFullGI;
		a_settings.EnableGI = true;
		a_settings.EnableExperimentalSpecularGI = false;
		a_settings.EnableBlur = true;
		a_settings.EnableTemporalDenoiser = false;
	}

	void ApplyReferencePreset(ScreenSpaceGI::Settings& a_settings)
	{
		ApplyAOGIPreset(a_settings);
		a_settings.NumSlices = 8;
		a_settings.NumSteps = 10;
	}

	bool IsAOOnlyPreset(const ScreenSpaceGI::Settings& a_settings, bool a_isVR)
	{
		return a_settings.EnableAdaptiveSampling && !a_settings.ExperimentalOCUEffectFoveation &&
		       a_settings.ResolutionMode == 0 &&
		       a_settings.NumSlices == 3 &&
		       a_settings.NumSteps == 6 &&
		       !a_settings.EnableBlur &&
		       !a_settings.EnableTemporalDenoiser &&
		       (!a_isVR || ApproximatelyEqual(a_settings.VRCullDistance, 1500.0f));
	}

	bool IsAOGIPreset(const ScreenSpaceGI::Settings& a_settings, bool a_isVR)
	{
		return a_settings.EnableAdaptiveSampling && !a_settings.ExperimentalOCUEffectFoveation &&
		       a_settings.ResolutionMode == 0 &&
		       a_settings.NumSlices == 4 &&
		       a_settings.NumSteps == 6 &&
		       a_settings.EnableBlur &&
		       !a_settings.EnableTemporalDenoiser &&
		       (!a_isVR || ApproximatelyEqual(a_settings.VRCullDistance, 1500.0f));
	}

	bool IsReferencePreset(const ScreenSpaceGI::Settings& a_settings, bool a_isVR)
	{
		auto baseline = a_settings;
		baseline.NumSlices = 4;
		baseline.NumSteps = 6;
		return a_settings.NumSlices == 8 && a_settings.NumSteps == 10 && IsAOGIPreset(baseline, a_isVR);
	}

	void ClampSampleCounts(ScreenSpaceGI::Settings& a_settings)
	{
		a_settings.NumSlices = std::clamp<uint>(a_settings.NumSlices, kNumSlicesMin, kNumSlicesMax);
		a_settings.NumSteps = std::clamp<uint>(a_settings.NumSteps, kNumStepsMin, kNumStepsMax);
	}

	void ApplyPlatformSettingOverrides(ScreenSpaceGI::Settings& a_settings)
	{
		ClampSampleCounts(a_settings);
		a_settings.ResolutionMode = ClampResolutionMode(a_settings.ResolutionMode);
		a_settings.ResourceProfile = ClampResourceProfile(a_settings.ResourceProfile);
		a_settings.VRCullDistance = ClampVRCullDistance(a_settings.VRCullDistance);
		if (!REL::Module::IsVR()) {
			a_settings.EnableFoveated = false;
			a_settings.ExperimentalOCUEffectFoveation = false;
			a_settings.UseStereoReproject = false;
			a_settings.CenterFullResMaskScale = 0.0f;
		} else {
			a_settings.EnableVanillaSSAO = false;
		}
		if (a_settings.ResourceProfile == ScreenSpaceGI::kResourceProfileAOOnly)
			DisableGIEffects(a_settings);
		SyncResolvedSharedMaskScale(a_settings);
	}

	bool DrawResolutionModeSelector(const char* a_tableId, int& a_resolutionMode)
	{
		bool clickedResolutionMode = false;
		if (ImGui::BeginTable(a_tableId, 3, ImGuiTableFlags_SizingStretchProp)) {
			ImGui::TableSetupColumn("FullRes", ImGuiTableColumnFlags_WidthStretch, 1.0f);
			ImGui::TableSetupColumn("HalfRes", ImGuiTableColumnFlags_WidthStretch, 1.0f);
			ImGui::TableSetupColumn("QuarterRes", ImGuiTableColumnFlags_WidthStretch, 1.0f);
			ImGui::TableNextRow();
			ImGui::TableNextColumn();
			clickedResolutionMode |= Util::Widgets::RadioButton("Full Res", &a_resolutionMode, 0);
			ImGui::TableNextColumn();
			clickedResolutionMode |= Util::Widgets::RadioButton("Half Res", &a_resolutionMode, 1);
			ImGui::TableNextColumn();
			clickedResolutionMode |= Util::Widgets::RadioButton("Quarter Res", &a_resolutionMode, 2);
			ImGui::EndTable();
		}
		return clickedResolutionMode;
	}

	float2 GetHardenedSsgiFrameDim(float2 a_renderTexSize)
	{
		float2 frameDim = Util::ConvertToDynamic(a_renderTexSize);
		frameDim = { floor(frameDim.x), floor(frameDim.y) };

		auto* depthSRV = Util::GetCurrentSceneDepthSRV();
		uint32_t depthWidth = 0;
		uint32_t depthHeight = 0;
		if (!Util::TryGetDepthSrvDimensions(depthSRV, depthWidth, depthHeight))
			return { std::max(1.0f, frameDim.x), std::max(1.0f, frameDim.y) };

		float scaleX = frameDim.x / a_renderTexSize.x;  // runtime ratio fallback
		float scaleY = frameDim.y / static_cast<float>(depthHeight);
		scaleY = std::clamp(scaleY, 0.25f, 2.0f);

		if (!REL::Module::IsVR()) {
			scaleX = frameDim.x / static_cast<float>(depthWidth);
		} else {
			const float perEyeFrameWidth = frameDim.x * 0.5f;
			const float combinedX = (perEyeFrameWidth * 2.0f) / static_cast<float>(depthWidth);
			const float perEyeX = perEyeFrameWidth / static_cast<float>(depthWidth);

			const int viewportWidthPerEye = static_cast<int>(std::floor(a_renderTexSize.x * 0.5f));
			switch (Util::DetectVRDepthLayout(depthWidth, viewportWidthPerEye)) {
			case Util::VRDepthLayout::CombinedStereo:
				scaleX = combinedX;
				break;
			case Util::VRDepthLayout::PerEye:
				scaleX = perEyeX;
				break;
			case Util::VRDepthLayout::Unknown:
			default:
				scaleX = std::abs(combinedX - scaleX) <= std::abs(perEyeX - scaleX) ? combinedX : perEyeX;
				break;
			}
		}

		scaleX = std::clamp(scaleX, 0.25f, 2.0f);

		float2 hardenedFrameDim = {
			floor(a_renderTexSize.x * scaleX),
			floor(a_renderTexSize.y * scaleY)
		};
		hardenedFrameDim.x = std::max(1.0f, hardenedFrameDim.x);
		hardenedFrameDim.y = std::max(1.0f, hardenedFrameDim.y);
		return hardenedFrameDim;
	}
}

////////////////////////////////////////////////////////////////////////////////////

void ScreenSpaceGI::RestoreDefaultSettings()
{
	const bool wasEnabled = settings.Enabled;
	runtimeToggle.ReplaceSettings(settings, Settings{}, &Settings::Enabled);
	ApplyPlatformSettingOverrides(settings);
	ClearScreenSpaceGIProfilerTimersIfDisabled(wasEnabled, settings);
	recompileFlag = true;
	MenuUI::FeaturePresets::Apply(*this, "Automatic");
}

std::vector<std::string> ScreenSpaceGI::GetPerformancePresetNames() const
{
	return { "AO only", "AO + GI", "Reference" };
}

std::string ScreenSpaceGI::GetPerformancePresetName() const
{
	const bool isVR = REL::Module::IsVR();
	return IsAOOnlyPreset(settings, isVR) ? "AO only" : IsAOGIPreset(settings, isVR)  ? "AO + GI" :
	                                                IsReferencePreset(settings, isVR) ? "Reference" :
	                                                                                    "";
}

bool ScreenSpaceGI::ApplyPerformancePreset(std::string_view a_name)
{
	if (a_name == "AO only")
		ApplyAOOnlyPreset(settings);
	else if (a_name == "AO + GI")
		ApplyAOGIPreset(settings);
	else if (a_name == "Reference")
		ApplyReferencePreset(settings);
	else
		return false;
	recompileFlag = true;
	return true;
}

std::string_view ScreenSpaceGI::ResolveAutomaticPerformancePreset(std::string_view a_name) const
{
	return settings.ResourceProfile == kResourceProfileAOOnly ? "AO only" : a_name;
}

void ScreenSpaceGI::SetGIEnabled(bool a_enabled)
{
	const bool previousGI = IsGIActive();
	const bool previousSpecularGI = IsSpecularGIActive();
	if (a_enabled) {
		settings.ResourceProfile = kResourceProfileFullGI;
		settings.EnableGI = true;
	} else {
		DisableGIEffects(settings);
	}
	recompileFlag |= previousGI != IsGIActive() || previousSpecularGI != IsSpecularGIActive();
}

void ScreenSpaceGI::SetGIResourcesRequested(bool a_enabled)
{
	settings.ResourceProfile = a_enabled ? kResourceProfileFullGI : kResourceProfileAOOnly;
	if (!a_enabled)
		SetGIEnabled(false);
}

void ScreenSpaceGI::DrawResourceSettings()
{
	bool keepGIResources = settings.ResourceProfile == kResourceProfileFullGI;
	if (Util::Widgets::Checkbox("Keep bounced lighting ready", &keepGIResources))
		SetGIResourcesRequested(keepGIResources);
	Util::AddTooltip("Keeps GI resources available while using AO only. Off disables GI and saves VRAM after you save settings and restart. Automatic preserves this choice.");
}

void ScreenSpaceGI::DrawResourceStatus() const
{
	if (!resourceProfileLatched)
		return;
	ImGui::Text("Active resources: %s", HasGIResources() ? "AO + GI" : "AO only");
	if (IsResourceProfileRestartPending())
		Util::Text::Warning(settings.ResourceProfile == kResourceProfileFullGI ?
								"AO + GI resources requested. Save settings and restart to make GI available." :
								"AO-only resources requested. Save settings and restart to release GI memory.");
}

void ScreenSpaceGI::DrawSettings()
{
	ApplyPlatformSettingOverrides(settings);
	SyncResolvedSharedMaskScale(settings);
	const bool isVR = REL::Module::IsVR();

	MenuUI::SettingsPage page("ScreenSpaceGI", {
												   { "preset", "Presets", "Choose the shadow and indirect-light baseline.", "AO and indirect-light baselines", true, true, "Choose the rendering foundation" },
												   { "coverage", "Coverage", "Choose the effects and area to process.", "Effects and processing area", true, true, nullptr },
												   { "quality", "Quality", "Choose the detail and processing budget.", "Resolution and sample budget", true, true, "Balance detail and appearance" },
												   { "look", "Look", "Refine shadows and bounced-light brightness and colour.", "Shadow strength and lighting", true, true, nullptr },
												   { "smoothing", "Smoothing", "Reduce noise after choosing the appearance.", "Temporal and spatial smoothing", true, true, nullptr },
												   { "diagnostics", "Diagnostics", "Inspect diagnostic buffer views.", "Diagnostic buffer views", true, false, nullptr },
											   });

	if (!page.Is("overview") && !page.Is("performance") && !page.Is("profiling")) {
		if (!ShadersOK())
			Util::Text::Error("Compute shaders failed to compile!");
	}
	if (page.Is("coverage") && !isVR) {
		const bool reverseDepth = globals::features::reverseZ.IsActive();
		auto guard = Util::DisableGuard(!IsEnabledRequested() || reverseDepth);
		bool enabled = !reverseDepth && settings.EnableVanillaSSAO;
		if (Util::Widgets::Checkbox("Vanilla SSAO", &enabled))
			settings.EnableVanillaSSAO = enabled;
		Util::AddTooltip(reverseDepth ? "Unavailable while Reverse Z is active. Screen Space GI's own ambient occlusion remains available." :
										"Adds Skyrim's original soft contact shadows on top of this effect. Usually leave off to avoid making corners and creases too dark.");
	}

	///////////////////////////////
	if (page.Is("coverage"))
		DrawOCUEffectFoveationSettings();

	{
		auto presetsAndQualityGuard = Util::DisableGuard(!IsEnabledRequested());

		if (page.Is("preset")) {
			MenuUI::FeaturePresets::Draw(*this, "SSGIPreset", [](std::string_view name) -> std::string_view {
				return name == "AO only"   ? "Full-resolution sampling with 3 slices and 6 steps; existing lighting choices are retained." :
				       name == "Reference" ? "Higher-cost reference sampling with 8 slices and 10 steps; existing lighting choices are retained." :
				                             "Sampling with 4 slices and 6 steps; existing lighting choices are retained.";
			});
			DrawResourceStatus();
		}
		if (page.Is("coverage")) {
			MenuUI::SectionPanelScope sectionPanels;
			MenuUI::SectionHeading("Effects and coverage");

			{
				MenuUI::DetailGrid controls("SSGIEffectsResources");
				controls.Next();
				bool enableGI = settings.EnableGI;
				if (Util::Widgets::Checkbox("Enable indirect lighting", &enableGI))
					SetGIEnabled(enableGI);
				Util::AddTooltip("Adds bounced light to ambient shadows. With AO-only resources, save settings and restart to enable it. Turning it off keeps AO and the current resources.");
				controls.Next();
				DrawResourceSettings();
				controls.Next();
				Util::Widgets::Checkbox("AO Interiors Only", &settings.AOInteriorsOnly);
				Util::AddTooltip("On: soft shadows in corners and creases appear indoors only. Off: they also appear outdoors.");
				controls.Next();
				const auto indirectDisabled = Util::DisableGuard(!settings.EnableGI);
				Util::Widgets::Checkbox("GI Interiors Only", &settings.ILInteriorsOnly);
				Util::AddTooltip("On: bounced light appears indoors only. Off: it also appears outdoors.");
			}

			{
				auto hqSpecGuard = Util::DisableGuard(!IsEnabledRequested() || !settings.EnableGI);
				recompileFlag |= Util::Widgets::Checkbox("(Experimental) HQ Specular IL", &settings.EnableExperimentalSpecularGI);
				if (auto _tt = Util::HoverTooltipWrapper())
					ImGui::Text("Uses more accurate reflections of bounced light. Off uses the normal reflection treatment. Experimental: may look grainy unless quality is raised, at extra cost.");
			}

			DrawResourceStatus();
		}
		if (page.Is("quality")) {
			MenuUI::SectionPanelScope sectionPanels;
			MenuUI::SectionHeading("Resolution and samples");

			if (isVR) {
				Util::Widgets::SliderFloat("AO/IL Cull Distance", &settings.VRCullDistance, kVRCullDistanceMin, kVRCullDistanceMax, "%.0f units");
				if (auto _tt = Util::HoverTooltipWrapper()) {
					ImGui::Text("0 disables. Lower values improve performance but reduce distant AO/IL.");
				}
				settings.VRCullDistance = ClampVRCullDistance(settings.VRCullDistance);
			}

			int numSlices = static_cast<int>(settings.NumSlices);
			if (Util::Widgets::SliderInt("Slices", &numSlices, kNumSlicesMin, kNumSlicesMax))
				settings.NumSlices = static_cast<uint>(std::clamp(numSlices, kNumSlicesMin, kNumSlicesMax));
			if (auto _tt = Util::HoverTooltipWrapper())
				ImGui::Text(
					"How many directions do the samples take.\n"
					"Controls noise.");

			int numSteps = static_cast<int>(settings.NumSteps);
			if (Util::Widgets::SliderInt("Steps Per Slice", &numSteps, kNumStepsMin, kNumStepsMax))
				settings.NumSteps = static_cast<uint>(std::clamp(numSteps, kNumStepsMin, kNumStepsMax));
			if (auto _tt = Util::HoverTooltipWrapper())
				ImGui::Text(
					"Samples per direction. Controls lighting accuracy and noise at large effect radii.");

			recompileFlag |= Util::Widgets::Checkbox("Adaptive Sampling", &settings.EnableAdaptiveSampling);
			if (auto _tt = Util::HoverTooltipWrapper()) {
				ImGui::Text("Uses fewer lighting checks in distant or simple areas to save work. Off keeps full sampling everywhere, which can retain more detail.");
			}

			const int previousResolutionMode = settings.ResolutionMode;
			settings.ResolutionMode = ClampResolutionMode(settings.ResolutionMode);

			const MenuUI::Choice resolutions[] = {
				{ "full", "Full resolution", "Maximum spatial detail", "Processes every pixel." },
				{ "half", "Half resolution", "Balance detail and cost", "Processes a reduced-resolution image." },
				{ "quarter", "Quarter resolution", "Lowest processing cost", "Processes the smallest image." }
			};
			const int chosen = MenuUI::ChoiceCards("SSGIResolutionMode", settings.ResolutionMode, resolutions);
			if (chosen >= 0) {
				settings.ResolutionMode = chosen;
				settings.CenterFullResMaskScale = 0.0f;
			}
			recompileFlag |= (settings.ResolutionMode != previousResolutionMode);
		}
	}

	///////////////////////////////
	if (page.Is("look")) {
		MenuUI::SectionPanelScope sectionPanels;
		MenuUI::SectionHeading("Shadow appearance");

		{
			auto visualGuard = Util::DisableGuard(!IsEnabledRequested());

			Util::Widgets::SliderFloat("AO Power", &settings.AOPower, 0.f, 6.f, "%.2f");
			Util::AddTooltip("Strength of soft shadows around corners and contact points. Higher values darken them.");

			{
				auto ilGuard = Util::DisableGuard(!settings.EnableGI);
				Util::Widgets::SliderFloat("IL Source Brightness", &settings.GIStrength, 0.f, 6.f, "%.2f");
				Util::AddTooltip("Brightness of light bouncing from visible surfaces. Higher values brighten the surrounding scene.");
			}

			ImGui::Separator();

			Util::Widgets::SliderFloat("AO radius", &settings.AORadius, 10.f, 1024.0f, "%.1f units");
			if (auto _tt = Util::HoverTooltipWrapper()) {
				std::vector<std::string> tooltipLines = {
					"Lower values keep soft shadows closer to corners and contact points.",
					Util::Units::FormatDistance(settings.AORadius)
				};
				Util::DrawMultiLineTooltip(tooltipLines);
			}

			{
				auto ilRadiusGuard = Util::DisableGuard(!settings.EnableGI);

				Util::Widgets::SliderFloat("IL radius", &settings.GIRadius, 10.f, 1024.0f, "%.1f units");
				if (auto _tt = Util::HoverTooltipWrapper()) {
					std::vector<std::string> tooltipLines = {
						"Higher values let bounced light reach farther across nearby surfaces.",
						Util::Units::FormatDistance(settings.GIRadius)
					};
					Util::DrawMultiLineTooltip(tooltipLines);
				}
			}

			Util::Widgets::SliderFloat("Min Screen Radius", &settings.MinScreenRadius, 0.f, 0.05f, "%.3f");
			if (auto _tt = Util::HoverTooltipWrapper())
				ImGui::Text(
					"The minimum screen-space effect radius as proportion of display width, to prevent far field AO being too small.");

			Util::Widgets::SliderFloat2("Depth Fade Range", &settings.DepthFadeRange.x, 1e4, 5e4, "%.0f units");
			if (auto _tt = Util::HoverTooltipWrapper()) {
				std::vector<std::string> tooltipLines = {
					"Distance range where depth-based effects fade out.",
					"Near: " + Util::Units::FormatDistance(settings.DepthFadeRange.x),
					"Far: " + Util::Units::FormatDistance(settings.DepthFadeRange.y)
				};
				Util::DrawMultiLineTooltip(tooltipLines);
			}

			ImGui::Separator();

			Util::Widgets::SliderFloat("Thickness", &settings.Thickness, 0.f, 128.0f, "%.1f units");
			if (auto _tt = Util::HoverTooltipWrapper()) {
				std::vector<std::string> tooltipLines = {
					"How thick the occluders are. Only affects AO.",
					Util::Units::FormatDistance(settings.Thickness)
				};
				Util::DrawMultiLineTooltip(tooltipLines);
			}
		}

		///////////////////////////////
	}
	if (page.Is("look")) {
		MenuUI::SectionPanelScope sectionPanels;
		MenuUI::SectionHeading("Indirect light (GI)", "These controls adjust bounced light. Enable indirect lighting in Coverage to use them.");
		if (!settings.EnableGI && MenuUI::AvailabilityNotice("GI is off.", "Open Coverage"))
			MenuUI::SettingsPage::Select("ScreenSpaceGI", "coverage");

		{
			auto visualILGuard = Util::DisableGuard(!IsEnabledRequested() || !settings.EnableGI);

			Util::Widgets::SliderFloat("IL Distance Compensation", &settings.GIDistanceCompensation, -5.0f, 5.0f, "%.1f");
			if (auto _tt = Util::HoverTooltipWrapper())
				ImGui::Text("Adjusts the contribution from distant bounced light. Higher values brighten it; lower values dim it.");

			ImGui::Separator();

			Util::PercentageSlider("IL Saturation", &settings.GISaturation);
		}

		///////////////////////////////
	}
	if (page.Is("smoothing")) {
		MenuUI::SectionPanelScope sectionPanels;
		MenuUI::SectionHeading("Smoothing");

		{
			auto denoiseGuard = Util::DisableGuard(!IsEnabledRequested());

			{
				MenuUI::DetailGrid denoisers("denoisers");
				denoisers.Next();
				recompileFlag |= Util::Widgets::Checkbox("Temporal Denoiser", &settings.EnableTemporalDenoiser);
				Util::AddTooltip("Combines lighting across recent frames to reduce grain. Off reacts immediately but looks noisier. On may leave brief trails after movement.");
				denoisers.Next();
				Util::Widgets::Checkbox("Blur", &settings.EnableBlur);
				Util::AddTooltip("Smooths grain in nearby shadows and bounced light. Off keeps sharper but noisier detail.");
			}

			ImGui::Separator();

			{
				auto temporalGuard = Util::DisableGuard(!settings.EnableTemporalDenoiser);
				Util::Widgets::SliderInt("Max Frame Accumulation", (int*)&settings.MaxAccumFrames, 1, 64, "%d", ImGuiSliderFlags_AlwaysClamp);
				if (auto _tt = Util::HoverTooltipWrapper())
					ImGui::Text("How many past frames to accumulate results with. Higher values are less noisy but potentially cause ghosting.");
			}

			ImGui::Separator();

			{
				auto disocclusionGuard = Util::DisableGuard(!settings.EnableTemporalDenoiser && !settings.EnableGI);

				Util::PercentageSlider("Movement Disocclusion", &settings.DepthDisocclusion, 0.f, 20.f);
				if (auto _tt = Util::HoverTooltipWrapper())
					ImGui::Text(
						"Stops old lighting lingering after movement. Lower values clear it more quickly but can reveal more grain.");

				ImGui::Separator();
			}

			{
				auto blurGuard = Util::DisableGuard(!settings.EnableBlur);
				Util::Widgets::SliderFloat("Blur Radius", &settings.BlurRadius, 0.f, 30.f, "%.1f px");

				Util::Widgets::SliderFloat("Geometry Weight", &settings.DistanceNormalisation, 0.f, 5.f, "%.2f");
				if (auto _tt = Util::HoverTooltipWrapper())
					ImGui::Text(
						"Higher values keep smoothing from crossing object edges, preserving sharper boundaries.");
			}
		}

		///////////////////////////////
	}
	if (page.Is("diagnostics")) {
		MenuUI::SectionPanelScope sectionPanels;
		MenuUI::SectionHeading("Buffer Viewer");

		static float debugRescale = .3f;
		Util::Widgets::SliderFloat("View Resize", &debugRescale, 0.f, 1.f);

		BUFFER_VIEWER_NODE(texNoise, debugRescale)
		BUFFER_VIEWER_NODE(texWorkingDepth, debugRescale)
		BUFFER_VIEWER_NODE(texPrevGeo, debugRescale)
		BUFFER_VIEWER_NODE_TITLE(texRadianceTemp, "Radiance", debugRescale)
		BUFFER_VIEWER_NODE(texAo[0], debugRescale)
		BUFFER_VIEWER_NODE(texAo[1], debugRescale)
		BUFFER_VIEWER_NODE(texIlY[0], debugRescale)
		BUFFER_VIEWER_NODE(texIlY[1], debugRescale)
		BUFFER_VIEWER_NODE(texIlCoCg[0], debugRescale)
		BUFFER_VIEWER_NODE(texIlCoCg[1], debugRescale)
	}
}

void ScreenSpaceGI::SetOCUEffectFoveationEnabled(bool a_enabled)
{
	a_enabled = REL::Module::IsVR() && a_enabled;
	if (settings.ExperimentalOCUEffectFoveation == a_enabled)
		return;
	settings.ExperimentalOCUEffectFoveation = a_enabled;
	recompileFlag = true;
	queuedResetHistory.store(true, std::memory_order_release);
	ocuEffectActive.store(false, std::memory_order_relaxed);
	ocuEffectStatus.store(a_enabled ? "Native sampling: awaiting SSGI pass" : "OCU peripheral sampling disabled", std::memory_order_relaxed);
}

void ScreenSpaceGI::DrawOCUEffectFoveationSettings()
{
	if (!REL::Module::IsVR())
		return;
	bool enabled = settings.ExperimentalOCUEffectFoveation;
	if (Util::Widgets::Checkbox("OCU peripheral sampling (experimental)", &enabled))
		SetOCUEffectFoveationEnabled(enabled);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::TextWrapped("Use OCU eye positions and foveation rings to reduce peripheral AO/GI samples, preserving central samples and enabled lighting effects.");
		ImGui::TextWrapped("Requires no upscaling or render scale. Falls back to native quality without an OCU profile. Experimental: peripheral noise and moving-eye quality need HMD testing.");
		ImGui::TextWrapped("Overrides SSGI FOV. Stereo Sync and Stereo Reprojection retain their behavior and native sampling.");
	}
	if (settings.ExperimentalOCUEffectFoveation)
		ImGui::TextDisabled("%s", ocuEffectStatus.load(std::memory_order_relaxed));
}

bool ScreenSpaceGI::IsRuntimeEnabled() const
{
	return loaded && settings.Enabled;
}

ScreenSpaceGIFoveation::Status ScreenSpaceGI::GetFoveationStatus() const
{
	return ResolveSharedMaskStatus(settings, IsRuntimeEnabled());
}

void ScreenSpaceGI::SetFoveationEnabled(bool a_enabled)
{
	a_enabled = REL::Module::IsVR() && a_enabled;
	if (settings.EnableFoveated != a_enabled) {
		settings.EnableFoveated = a_enabled;
		queuedResetHistory.store(true, std::memory_order_release);
	}
	SyncResolvedSharedMaskScale(settings);
}

void ScreenSpaceGI::DrawFoveationSettings()
{
	if (!REL::Module::IsVR()) {
		MenuUI::AvailabilityNotice("SSGI FOV is available only in VR.");
		return;
	}

	ApplyPlatformSettingOverrides(settings);
	SyncResolvedSharedMaskScale(settings);
	const bool featureRuntimeActive = loaded && IsEnabledRequested();
	{
		auto featureGuard = Util::DisableGuard(!featureRuntimeActive);
		DrawOCUEffectFoveationSettings();
	}
	const bool foveatedAvailable = globals::features::upscaling.IsSharedFoveatedMaskActive();
	bool foveatedEnabled = settings.EnableFoveated;
	{
		auto foveatedGuard = Util::DisableGuard(!featureRuntimeActive || !foveatedAvailable || settings.ExperimentalOCUEffectFoveation);
		if (Util::Widgets::Checkbox("SSGI FOV", &foveatedEnabled))
			SetFoveationEnabled(foveatedEnabled);
	}
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::TextUnformatted("Uses the fitted CSX visible mask for full-resolution AO.");
		ImGui::TextWrapped("GI, temporal denoising, reduced resolution and stereo processing use regular SSGI to preserve the selected settings.");
		ImGui::TextWrapped("The FOV request is retained and becomes active again with compatible AO settings.");
		if (!loaded)
			ImGui::TextUnformatted("Requires Screen Space GI.");
		else if (!featureRuntimeActive)
			ImGui::TextUnformatted("Requires Screen Space GI to be enabled.");
		else if (!foveatedAvailable)
			ImGui::TextUnformatted("Requires active foveated upscaling.");
	}
	if (!loaded)
		MenuUI::AvailabilityNotice("SSGI FOV requires Screen Space GI.");
	else if (!featureRuntimeActive)
		MenuUI::AvailabilityNotice("Enable Screen Space GI to use SSGI FOV.");
	else if (settings.ExperimentalOCUEffectFoveation)
		MenuUI::AvailabilityNotice("OCU peripheral sampling takes precedence. Turn it off to use SSGI FOV.");
	else if (!foveatedAvailable)
		MenuUI::AvailabilityNotice("SSGI FOV needs active foveated upscaling. Complete Display > VR > FOV setup.");

	ImGui::Spacing();

	SyncResolvedSharedMaskScale(settings);
	if (settings.EnableFoveated && featureRuntimeActive)
		ImGui::TextWrapped("%s", GetFoveationStatus().GetDescription());
	DrawResourceStatus();
}

void ScreenSpaceGI::DrawPerformanceSettings(bool a_advanced)
{
	ApplyPlatformSettingOverrides(settings);
	SyncResolvedSharedMaskScale(settings);
	const bool isVR = REL::Module::IsVR();

	if (!ShadersOK())
		Util::Text::Error("Compute shaders failed to compile!");

	DrawScreenSpaceGIEnabledCheckbox(*this);
	const auto featureDisabled = Util::DisableGuard(!IsEnabledRequested());

	DrawOCUEffectFoveationSettings();

	{
		auto guard = Util::DisableGuard(!IsEnabledRequested());
		DrawResourceSettings();
	}

	{
		auto guard = Util::DisableGuard(!IsEnabledRequested());
		Util::Widgets::Checkbox("AO Interiors Only", &settings.AOInteriorsOnly);
	}

	if (isVR) {
		Util::Widgets::SliderFloat("AO/IL Cull Distance", &settings.VRCullDistance, kVRCullDistanceMin, kVRCullDistanceMax, "%.0f units");
		settings.VRCullDistance = ClampVRCullDistance(settings.VRCullDistance);
	}

	recompileFlag |= Util::Widgets::Checkbox("Adaptive Sampling", &settings.EnableAdaptiveSampling);

	const int previousResolutionMode = settings.ResolutionMode;
	settings.ResolutionMode = ClampResolutionMode(settings.ResolutionMode);
	DrawResolutionModeSelector("SSGIPerformanceResolutionMode", settings.ResolutionMode);
	settings.ResolutionMode = ClampResolutionMode(settings.ResolutionMode);
	if (settings.ResolutionMode != previousResolutionMode) {
		settings.CenterFullResMaskScale = 0.0f;
		recompileFlag = true;
	}

	if (a_advanced) {
		MenuUI::SectionPanelScope sectionPanels;
		MenuUI::SectionHeading("Sampling");
		int numSlices = static_cast<int>(settings.NumSlices);
		if (Util::Widgets::SliderInt("Slices", &numSlices, kNumSlicesMin, kNumSlicesMax))
			settings.NumSlices = static_cast<uint>(std::clamp(numSlices, kNumSlicesMin, kNumSlicesMax));
		int numSteps = static_cast<int>(settings.NumSteps);
		if (Util::Widgets::SliderInt("Steps Per Slice", &numSteps, kNumStepsMin, kNumStepsMax))
			settings.NumSteps = static_cast<uint>(std::clamp(numSteps, kNumStepsMin, kNumStepsMax));
	}

	DrawResourceStatus();
}

bool ScreenSpaceGI::IsPerformanceCostMeasurementReady() const
{
	return !Util::IsRuntimeToggleBlocked(globals::state) && (settings.Enabled != 0) == IsEnabledRequested();
}

json ScreenSpaceGI::CapturePerformanceSettingsState() const
{
	return CapturePerformanceCostMeasurementState();
}

void ScreenSpaceGI::SetPerformanceCostMeasurementEnabled(bool a_enabled)
{
	if (!a_enabled) {
		SetEnabled(false);
		return;
	}

	Settings defaults{};
	defaults.Enabled = true;
	defaults.ResourceProfile = settings.ResourceProfile;
	json restored = defaults;
	LoadSettings(restored);
}

json ScreenSpaceGI::CapturePerformanceCostMeasurementState() const
{
	json captured = settings;
	captured["Enabled"] = IsEnabledRequested();
	return captured;
}

void ScreenSpaceGI::RestorePerformanceCostMeasurementState(const json& a_state)
{
	if (!a_state.is_object())
		return;

	auto restored = a_state;
	LoadSettings(restored);
}

void ScreenSpaceGI::LoadSettings(json& o_json)
{
	const auto previous = settings;
	const auto shaderConfiguration = [this] {
		return std::tuple{ IsGIActive(), IsSpecularGIActive(),
			settings.ResolutionMode, settings.EnableTemporalDenoiser, settings.EnableAdaptiveSampling,
			settings.ExperimentalOCUEffectFoveation, HasGIResources() };
	};
	const auto previousShaderConfiguration = shaderConfiguration();
	const bool wasEnabled = settings.Enabled;
	runtimeToggle.ReplaceSettings(settings, o_json.get<Settings>(), &Settings::Enabled);
	settings.ResolutionMode = std::clamp(settings.ResolutionMode, 0, 2);
	if (!o_json.contains("EnableFoveated") && o_json.contains("FoveatedPresetMode")) {
		// Backward compatibility: legacy foveated preset modes map to the new single toggle.
		const int legacyFoveatedMode = std::clamp(o_json.value("FoveatedPresetMode", 0), 0, 2);
		settings.EnableFoveated = legacyFoveatedMode != 0;
	}
	if (!o_json.contains("ResourceProfile")) {
		// Existing VR configs that already run GI keep full resources; AO-only VR configs move to the lean profile.
		settings.ResourceProfile = (REL::Module::IsVR() && !settings.EnableGI) ? kResourceProfileAOOnly : kResourceProfileFullGI;
	}
	// Backward compatibility: older configs used a single InteriorsOnly toggle.
	if (o_json.contains("InteriorsOnly") &&
		!o_json.contains("AOInteriorsOnly") &&
		!o_json.contains("ILInteriorsOnly")) {
		const bool legacyInteriorsOnly = o_json.value("InteriorsOnly", settings.AOInteriorsOnly);
		settings.AOInteriorsOnly = legacyInteriorsOnly;
		settings.ILInteriorsOnly = legacyInteriorsOnly;
	}
	if (!REL::Module::IsVR()) {
		ResetVRSpecificSettings(settings);
	}
	ApplyPlatformSettingOverrides(settings);
	ClearScreenSpaceGIProfilerTimersIfDisabled(wasEnabled, settings);

	recompileFlag |= previousShaderConfiguration != shaderConfiguration();
	if (settings != previous)
		queuedResetHistory.store(true, std::memory_order_release);
}

void ScreenSpaceGI::SaveSettings(json& o_json)
{
	ApplyPlatformSettingOverrides(settings);
	o_json = settings;
	o_json["Enabled"] = IsEnabledRequested();
	if (!REL::Module::IsVR()) {
		StripVRSpecificSettings(o_json);
	}
}

RE::BSEventNotifyControl ScreenSpaceGI::MenuOpenCloseEventHandler::ProcessEvent(
	const RE::MenuOpenCloseEvent* a_event,
	RE::BSTEventSource<RE::MenuOpenCloseEvent>*)
{
	if (a_event && a_event->menuName == RE::LoadingMenu::MENU_NAME && !a_event->opening)
		globals::features::screenSpaceGI.queuedResetHistory.store(true, std::memory_order_release);

	return RE::BSEventNotifyControl::kContinue;
}

bool ScreenSpaceGI::MenuOpenCloseEventHandler::Register()
{
	static MenuOpenCloseEventHandler singleton;
	static bool registered = false;

	if (registered)
		return true;

	const auto ui = globals::game::ui;
	if (!ui) {
		logger::error("[SSGI] UI event source not found; loading-screen history reset disabled");
		return false;
	}

	const auto source = ui->GetEventSource<RE::MenuOpenCloseEvent>();
	if (!source) {
		logger::error("[SSGI] MenuOpenCloseEvent source not found; loading-screen history reset disabled");
		return false;
	}

	source->AddEventSink(&singleton);
	registered = true;
	logger::info("[SSGI] Registered loading-screen history reset handler");
	return true;
}

void ScreenSpaceGI::PostPostLoad()
{
	MenuOpenCloseEventHandler::Register();
}

void ScreenSpaceGI::SetupResources()
{
	idleOutputsCleared = false;
	auto renderer = globals::game::renderer;
	auto device = globals::d3d::device;

	ApplyPlatformSettingOverrides(settings);
	const int previousActiveResourceProfile = activeResourceProfile;
	const bool prepareCache = !resourceProfileLatched && globals::shaderCache->IsDiskCacheActive() && globals::shaderCache->IsSkipUnchangedShaders();
	LatchResourceProfile();
	const bool allocateGIResources = HasGIResources();
	if (previousActiveResourceProfile != activeResourceProfile)
		recompileFlag = true;
	static ID3D11Device* staticResourceDevice = nullptr;
	if (staticResourceDevice != device) {
		texNoise = nullptr;
		linearClampSampler = nullptr;
		pointClampSampler = nullptr;
		ClearShaderCache();
		staticResourceDevice = device;
	}
	logger::info("SSGI resource profile: {}", allocateGIResources ? "Full GI resources" : "AO-only resources");

	// SetupResources can run multiple times during runtime/device resets.
	// Drop profile-specific allocations first so stale GI resources are not kept alive accidentally.
	texRadiance = nullptr;
	texRadianceTemp = nullptr;
	for (auto& uav : uavRadiance)
		uav = nullptr;
	texWorkingDepth = nullptr;
	for (auto& uav : uavWorkingDepth)
		uav = nullptr;
	texNormal = nullptr;
	for (auto& uav : uavNormal)
		uav = nullptr;
	texIlY[0] = nullptr;
	texIlY[1] = nullptr;
	texIlCoCg[0] = nullptr;
	texIlCoCg[1] = nullptr;
	texGiSpecular[0] = nullptr;
	texGiSpecular[1] = nullptr;
	texCenterIlY = nullptr;
	texCenterIlCoCg = nullptr;
	texCenterGiSpecular = nullptr;
	outputAoIdx = 0;
	outputIlIdx = 0;
	centerRectCache = {};
	// Function-local ping-pong state survives target recreation; clear the new history before use.
	queuedResetHistory.store(true, std::memory_order_release);

	if (previousActiveResourceProfile != activeResourceProfile && globals::deferred) {
		globals::deferred->ClearShaderCache();
	}

	logger::debug("Creating buffers...");
	{
		ssgiCB = eastl::make_unique<ConstantBuffer>(ConstantBufferDesc<SSGICB>());
		ocuEffectCB = nullptr;
		try {
			if (REL::Module::IsVR())
				ocuEffectCB = eastl::make_unique<ConstantBuffer>(
					ConstantBufferDesc<OCUEffectFoveation::Constants>(), "ScreenSpaceGI::OCUEffectFoveation");
		} catch (const std::exception& e) {
			logger::warn("OCU effect constants unavailable; keeping native SSGI sampling: {}", e.what());
		}
	}

	logger::debug("Creating textures...");
	{
		D3D11_TEXTURE2D_DESC texDesc{
			.Width = 64,
			.Height = 64,
			.MipLevels = 1,
			.ArraySize = 1,
			.Format = DXGI_FORMAT_R32_UINT,
			.SampleDesc = { 1, 0 },
			.Usage = D3D11_USAGE_DEFAULT,
			.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS,
			.CPUAccessFlags = 0,
			.MiscFlags = 0
		};
		D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc = {
			.Format = texDesc.Format,
			.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D,
			.Texture2D = {
				.MostDetailedMip = 0,
				.MipLevels = texDesc.MipLevels }
		};
		D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc = {
			.Format = texDesc.Format,
			.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D,
			.Texture2D = { .MipSlice = 0 }
		};

		auto mainTex = renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kMAIN];
		REX::W32::AsReal(mainTex.texture)->GetDesc(&texDesc);
		texDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
		texDesc.CPUAccessFlags = 0;
		texDesc.MiscFlags = 0;
		const uint mipCount = Util::MipChainLength(texDesc.Width, texDesc.Height, 5);

		if (allocateGIResources) {
			srvDesc.Format = uavDesc.Format = texDesc.Format = DXGI_FORMAT_R11G11B10_FLOAT;
			texDesc.MipLevels = srvDesc.Texture2D.MipLevels = mipCount;
			uavDesc.Texture2D.MipSlice = 0;

			texRadiance = eastl::make_unique<Texture2D>(texDesc, "ScreenSpaceGI::Radiance");
			texRadiance->CreateSRV(srvDesc);

			// Create individual UAVs for each mip level for prefiltering
			for (uint i = 0; i < mipCount; ++i) {
				D3D11_UNORDERED_ACCESS_VIEW_DESC mipUavDesc = {
					.Format = DXGI_FORMAT_R11G11B10_FLOAT,
					.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D,
					.Texture2D = { .MipSlice = i }
				};
				DX::ThrowIfFailed(device->CreateUnorderedAccessView(texRadiance->resource.get(), &mipUavDesc, uavRadiance[i].put()));
				Util::SetResourceName(uavRadiance[i].get(), "ScreenSpaceGI::Radiance::Mip%u UAV", i);
			}

			// Staging texture for mip 0 radiance. radianceDisocc writes it directly,
			// prefilterRadiance reads it as SRV and writes the mip chain back to texRadiance.
			// Avoids a full-texture CopySubresourceRegion each frame.
			D3D11_TEXTURE2D_DESC tempTexDesc = texDesc;
			tempTexDesc.MipLevels = 1;
			tempTexDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;

			D3D11_SHADER_RESOURCE_VIEW_DESC tempSrvDesc = {
				.Format = DXGI_FORMAT_R11G11B10_FLOAT,
				.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D,
				.Texture2D = {
					.MostDetailedMip = 0,
					.MipLevels = 1 }
			};

			D3D11_UNORDERED_ACCESS_VIEW_DESC tempUavDesc = {
				.Format = DXGI_FORMAT_R11G11B10_FLOAT,
				.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D,
				.Texture2D = { .MipSlice = 0 }
			};

			texRadianceTemp = eastl::make_unique<Texture2D>(tempTexDesc, "ScreenSpaceGI::RadianceTemp");
			texRadianceTemp->CreateSRV(tempSrvDesc);
			texRadianceTemp->CreateUAV(tempUavDesc);
		}

		texDesc.Format = srvDesc.Format = uavDesc.Format = DXGI_FORMAT_R16_FLOAT;
		texDesc.MipLevels = srvDesc.Texture2D.MipLevels = mipCount;

		{
			texWorkingDepth = eastl::make_unique<Texture2D>(texDesc, "ScreenSpaceGI::WorkingDepth");
			texWorkingDepth->CreateSRV(srvDesc);
			for (uint i = 0; i < mipCount; ++i) {
				uavDesc.Texture2D.MipSlice = i;
				DX::ThrowIfFailed(device->CreateUnorderedAccessView(texWorkingDepth->resource.get(), &uavDesc, uavWorkingDepth[i].put()));
				Util::SetResourceName(uavWorkingDepth[i].get(), "ScreenSpaceGI::WorkingDepth::Mip%u UAV", i);
			}
		}

		srvDesc.Format = uavDesc.Format = texDesc.Format = DXGI_FORMAT_R8G8_UNORM;
		texDesc.MipLevels = srvDesc.Texture2D.MipLevels = allocateGIResources ? mipCount : 1u;
		{
			texNormal = eastl::make_unique<Texture2D>(texDesc, "ScreenSpaceGI::Normals");
			texNormal->CreateSRV(srvDesc);
			for (uint i = 0; i < texDesc.MipLevels; ++i) {
				uavDesc.Texture2D.MipSlice = i;
				DX::ThrowIfFailed(device->CreateUnorderedAccessView(texNormal->resource.get(), &uavDesc, uavNormal[i].put()));
				Util::SetResourceName(uavNormal[i].get(), "ScreenSpaceGI::Normals::Mip%u UAV", i);
			}
		}

		uavDesc.Texture2D.MipSlice = 0;
		texDesc.MipLevels = srvDesc.Texture2D.MipLevels = 1;
		if (allocateGIResources) {
			srvDesc.Format = uavDesc.Format = texDesc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
			{
				texIlY[0] = eastl::make_unique<Texture2D>(texDesc);
				texIlY[0]->CreateSRV(srvDesc);
				texIlY[0]->CreateUAV(uavDesc);

				texIlY[1] = eastl::make_unique<Texture2D>(texDesc);
				texIlY[1]->CreateSRV(srvDesc);
				texIlY[1]->CreateUAV(uavDesc);

				texGiSpecular[0] = eastl::make_unique<Texture2D>(texDesc);
				texGiSpecular[0]->CreateSRV(srvDesc);
				texGiSpecular[0]->CreateUAV(uavDesc);

				texGiSpecular[1] = eastl::make_unique<Texture2D>(texDesc);
				texGiSpecular[1]->CreateSRV(srvDesc);
				texGiSpecular[1]->CreateUAV(uavDesc);
			}
			srvDesc.Format = uavDesc.Format = texDesc.Format = DXGI_FORMAT_R16G16_FLOAT;
			{
				texIlCoCg[0] = eastl::make_unique<Texture2D>(texDesc);
				texIlCoCg[0]->CreateSRV(srvDesc);
				texIlCoCg[0]->CreateUAV(uavDesc);

				texIlCoCg[1] = eastl::make_unique<Texture2D>(texDesc);
				texIlCoCg[1]->CreateSRV(srvDesc);
				texIlCoCg[1]->CreateUAV(uavDesc);
			}
		}

		srvDesc.Format = uavDesc.Format = texDesc.Format = DXGI_FORMAT_R16_UNORM;
		{
			texAo[0] = eastl::make_unique<Texture2D>(texDesc, "ScreenSpaceGI::AO0");
			texAo[0]->CreateSRV(srvDesc);
			texAo[0]->CreateUAV(uavDesc);

			texAo[1] = eastl::make_unique<Texture2D>(texDesc, "ScreenSpaceGI::AO1");
			texAo[1]->CreateSRV(srvDesc);
			texAo[1]->CreateUAV(uavDesc);

			texCenterAo = eastl::make_unique<Texture2D>(texDesc, "ScreenSpaceGI::CenterAO");
			texCenterAo->CreateSRV(srvDesc);
			texCenterAo->CreateUAV(uavDesc);
		}
		srvDesc.Format = uavDesc.Format = texDesc.Format = DXGI_FORMAT_R8_UNORM;
		{
			texAccumFrames[0] = eastl::make_unique<Texture2D>(texDesc);
			texAccumFrames[0]->CreateSRV(srvDesc);
			texAccumFrames[0]->CreateUAV(uavDesc);

			texAccumFrames[1] = eastl::make_unique<Texture2D>(texDesc);
			texAccumFrames[1]->CreateSRV(srvDesc);
			texAccumFrames[1]->CreateUAV(uavDesc);
		}

		if (allocateGIResources) {
			srvDesc.Format = uavDesc.Format = texDesc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
			{
				texCenterIlY = eastl::make_unique<Texture2D>(texDesc);
				texCenterIlY->CreateSRV(srvDesc);
				texCenterIlY->CreateUAV(uavDesc);

				texCenterGiSpecular = eastl::make_unique<Texture2D>(texDesc);
				texCenterGiSpecular->CreateSRV(srvDesc);
				texCenterGiSpecular->CreateUAV(uavDesc);
			}

			srvDesc.Format = uavDesc.Format = texDesc.Format = DXGI_FORMAT_R16G16_FLOAT;
			{
				texCenterIlCoCg = eastl::make_unique<Texture2D>(texDesc);
				texCenterIlCoCg->CreateSRV(srvDesc);
				texCenterIlCoCg->CreateUAV(uavDesc);
			}
		}

		srvDesc.Format = uavDesc.Format = texDesc.Format = DXGI_FORMAT_R11G11B10_FLOAT;
		{
			texPrevGeo = eastl::make_unique<Texture2D>(texDesc);
			texPrevGeo->CreateSRV(srvDesc);
			texPrevGeo->CreateUAV(uavDesc);
		}
	}

	if (!texNoise || !texNoise->srv.get()) {
		logger::debug("Loading noise texture...");
		DirectX::ScratchImage image;
		try {
			std::filesystem::path path{ "Data\\Shaders\\ScreenSpaceGI\\fast_2uges.dds" };

			DX::ThrowIfFailed(LoadFromDDSFile(path.c_str(), DirectX::DDS_FLAGS_NONE, nullptr, image));
		} catch (const DX::com_exception& e) {
			logger::error("{}", e.what());
			return;
		}

		ID3D11Resource* pResource = nullptr;
		try {
			DX::ThrowIfFailed(CreateTexture(device,
				image.GetImages(), image.GetImageCount(),
				image.GetMetadata(), &pResource));
		} catch (const DX::com_exception& e) {
			logger::error("{}", e.what());
			return;
		}

		texNoise = eastl::make_unique<Texture2D>(reinterpret_cast<ID3D11Texture2D*>(pResource));

		D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc = {
			.Format = texNoise->desc.Format,
			.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D,
			.Texture2D = {
				.MostDetailedMip = 0,
				.MipLevels = 1 }
		};
		texNoise->CreateSRV(srvDesc);
	}

	if (!linearClampSampler || !pointClampSampler) {
		logger::debug("Creating samplers...");
		D3D11_SAMPLER_DESC samplerDesc = {
			.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR,
			.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP,
			.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP,
			.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP,
			.MaxAnisotropy = 1,
			.MinLOD = 0,
			.MaxLOD = D3D11_FLOAT32_MAX
		};
		DX::ThrowIfFailed(device->CreateSamplerState(&samplerDesc, linearClampSampler.put()));

		samplerDesc.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
		DX::ThrowIfFailed(device->CreateSamplerState(&samplerDesc, pointClampSampler.put()));
	}

	if (prepareCache || recompileFlag || !ShadersOK())
		CompileComputeShaders(nullptr, prepareCache);
}

void ScreenSpaceGI::SetupRenderTargetResources()
{
	SetupResources();
}

void ScreenSpaceGI::ClearShaderCache()
{
	queuedResetHistory.store(true, std::memory_order_release);
	static const std::vector<winrt::com_ptr<ID3D11ComputeShader>*> shaderPtrs = {
		&prefilterDepthsCompute,
		&prefilterRadianceCompute,
		&prefilterNormalCompute,
		&prefilterNormalAOOnlyCompute,
		&radianceDisoccCompute,
		&radianceDisoccAOOnlyCompute,
		&giCompute,
		&giAOOnlyCompute,
		&giOCUEffectCompute,
		&giAOOnlyOCUEffectCompute,
		&giEye0OnlyCompute,
		&giAOOnlyEye0OnlyCompute,
		&centerGIMaskedCompute,
		&centerGIMaskedAOOnlyCompute,
		&blurCompute,
		&stereoSyncCompute,
		&stereoSyncAOOnlyCompute,
		&reprojectCompute,
		&reprojectAOOnlyCompute,
		&centerStereoSyncCompute,
		&centerStereoSyncAOOnlyCompute,
		&upsampleCompute,
		&upsampleAOOnlyCompute,
		&centerBlendCompute,
		&centerBlendAOOnlyCompute
	};

	for (auto shader : shaderPtrs)
		*shader = nullptr;

	CompileComputeShaders();
}

bool ScreenSpaceGI::CompileComputeShaders(Util::ShaderCompileTiming* a_timing, bool a_prepareCache)
{
	struct ShaderCompileInfo
	{
		winrt::com_ptr<ID3D11ComputeShader>* programPtr;
		std::string_view filename;
		std::vector<std::pair<const char*, const char*>> defines;
		bool includeResolutionDefines = true;
		bool includeTemporalDefines = true;
		bool includeGIDefines = true;
		bool includeAdaptiveSamplingDefines = false;
	};

	std::vector<ShaderCompileInfo> optionalShaderInfos;
	std::vector<ShaderCompileInfo>
		shaderInfos = {
			{ &prefilterDepthsCompute, "prefilterDepths.cs.hlsl", { { "LINEAR_FILTER", "" } } },
			{ &prefilterNormalAOOnlyCompute, "prefilterNormal.cs.hlsl", {}, true, false, false },
			{ &radianceDisoccAOOnlyCompute, "radianceDisocc.cs.hlsl", {}, true, true, false },
			{ &giAOOnlyCompute, "gi.cs.hlsl", {}, true, true, false, true },
			{ &centerGIMaskedAOOnlyCompute, "gi.cs.hlsl", { { "CENTER_FULL_PASS", "" } }, false, false, false, true },
			{ &upsampleAOOnlyCompute, "upsample.cs.hlsl", {}, true, false, false },
			{ &centerBlendAOOnlyCompute, "centerBlend.cs.hlsl", {}, false, false, false },
		};
	if (REL::Module::IsVR()) {
		if (settings.ExperimentalOCUEffectFoveation)
			optionalShaderInfos.push_back({ &giAOOnlyOCUEffectCompute, "giOCUEffect.cs.hlsl", {}, true, true, false, true });
		shaderInfos.push_back({ &giAOOnlyEye0OnlyCompute, "gi.cs.hlsl", { { "STEREO_EYE0_ONLY", "" }, { "FRAMEBUFFER", "" } }, true, true, false, true });
		shaderInfos.push_back({ &reprojectAOOnlyCompute, "reproject.cs.hlsl", { { "FRAMEBUFFER", "" } }, true, false, false });
		shaderInfos.push_back({ &stereoSyncAOOnlyCompute, "stereoSync.cs.hlsl", { { "FRAMEBUFFER", "" } }, true, false, false });
		shaderInfos.push_back({ &centerStereoSyncAOOnlyCompute, "stereoSync.cs.hlsl", { { "FRAMEBUFFER", "" }, { "CENTER_DISPATCH", "" } }, false, false, false });
	}
	const auto aoShaderCount = shaderInfos.size();
	if (HasGIResources() || a_prepareCache) {
		shaderInfos.push_back({ &prefilterNormalCompute, "prefilterNormal.cs.hlsl", { { "GI", "" } }, true, false, false });
		shaderInfos.push_back({ &prefilterRadianceCompute, "prefilterRadiance.cs.hlsl", {} });
		shaderInfos.push_back({ &radianceDisoccCompute, "radianceDisocc.cs.hlsl", {} });
		shaderInfos.push_back({ &giCompute, "gi.cs.hlsl", {}, true, true, true, true });
		if (HasGIResources() && REL::Module::IsVR() && settings.ExperimentalOCUEffectFoveation)
			optionalShaderInfos.push_back({ &giOCUEffectCompute, "giOCUEffect.cs.hlsl", {}, true, true, true, true });
		shaderInfos.push_back({ &centerGIMaskedCompute, "gi.cs.hlsl", { { "CENTER_FULL_PASS", "" } }, false, false, true, true });
		shaderInfos.push_back({ &blurCompute, "blur.cs.hlsl", {} });
		if (REL::Module::IsVR()) {
			shaderInfos.push_back({ &giEye0OnlyCompute, "gi.cs.hlsl", { { "GI", "" }, { "STEREO_EYE0_ONLY", "" }, { "FRAMEBUFFER", "" } }, true, true, false, true });
			shaderInfos.push_back({ &reprojectCompute, "reproject.cs.hlsl", { { "GI", "" }, { "FRAMEBUFFER", "" } }, true, false, false });
			shaderInfos.push_back({ &stereoSyncCompute, "stereoSync.cs.hlsl", { { "FRAMEBUFFER", "" } }, true, false, true });
			shaderInfos.push_back({ &centerStereoSyncCompute, "stereoSync.cs.hlsl", { { "FRAMEBUFFER", "" }, { "CENTER_DISPATCH", "" } }, false, false, true });
		}
		shaderInfos.push_back({ &upsampleCompute, "upsample.cs.hlsl", {} });
		shaderInfos.push_back({ &centerBlendCompute, "centerBlend.cs.hlsl", {}, false, false });
	}
	const auto buildDefines = [](const ShaderCompileInfo& info, int resolution, bool temporal, bool adaptive, bool gi, bool specular) {
		auto defines = info.defines;
		if (REL::Module::IsVR())
			defines.push_back({ "VR", "" });
		if (info.includeResolutionDefines && (resolution == 1 || resolution == 2))
			defines.push_back({ resolution == 1 ? "HALF_RES" : "QUARTER_RES", "" });
		if (info.includeTemporalDefines && temporal)
			defines.push_back({ "TEMPORAL_DENOISER", "" });
		if (info.includeGIDefines && gi)
			defines.push_back({ "GI", "" });
		if (info.includeGIDefines && specular)
			defines.push_back({ "GI_SPECULAR", "" });
		if (info.includeAdaptiveSamplingDefines && adaptive)
			defines.push_back({ "ADAPTIVE_SAMPLING", "" });
		return defines;
	};
	if (a_prepareCache && globals::shaderCache->IsDiskCacheActive() && globals::shaderCache->IsSkipUnchangedShaders()) {
		std::set<std::pair<std::string_view, std::string>> prepared;
		unsigned failures = 0;
		for (int resolution = 0; resolution < 3; ++resolution)
			for (bool temporal : { false, true })
				for (bool adaptive : { false, true })
					for (bool gi : { false, true })
						for (const auto& info : shaderInfos) {
							const auto defines = buildDefines(info, resolution, temporal, adaptive, gi, false);
							std::vector<D3D_SHADER_MACRO> macros;
							for (const auto& [name, value] : defines)
								macros.push_back({ name, value });
							if (!prepared.emplace(info.filename, Util::ShaderDefines::Serialize(macros)).second)
								continue;
							const auto path = std::filesystem::path("Data/Shaders/ScreenSpaceGI") / info.filename;
							if (!Util::PrecacheShader(path.c_str(), defines, "cs_5_0"))
								++failures;
						}
		if (failures)
			logger::warn("SSGI startup shader cache: {} variants unavailable; matching requests will retry on demand", failures);
		else
			logger::info("SSGI startup shader cache: prepared {} AO/GI variants; disk writes may still be pending", prepared.size());
	}
	if (a_prepareCache && !recompileFlag && RequiredShadersOK())
		return true;
	if (!HasGIResources())
		shaderInfos.resize(aoShaderCount);
	const auto compileShader = [&](const ShaderCompileInfo& info) {
		const auto defines = buildDefines(info, settings.ResolutionMode, settings.EnableTemporalDenoiser,
			settings.EnableAdaptiveSampling, IsGIActive(), IsSpecularGIActive());
		const auto path = std::filesystem::path("Data/Shaders/ScreenSpaceGI") / info.filename;
		winrt::com_ptr<ID3D11ComputeShader> shader;
		shader.attach(reinterpret_cast<ID3D11ComputeShader*>(
			Util::CompileShader(path.c_str(), defines, "cs_5_0", "main", a_timing)));
		return shader;
	};

	// Optional variants must never retain a previous permutation after failure.
	giAOOnlyOCUEffectCompute = nullptr;
	giOCUEffectCompute = nullptr;
	if (!HasGIResources())
		prefilterNormalCompute = nullptr;
	std::vector<winrt::com_ptr<ID3D11ComputeShader>> compiledShaders(shaderInfos.size());
	bool compilationComplete = true;
	try {
		for (std::size_t i = 0; i < shaderInfos.size(); ++i) {
			compiledShaders[i] = compileShader(shaderInfos[i]);
			compilationComplete = compiledShaders[i] && compilationComplete;
		}
	} catch (const std::exception& error) {
		logger::warn("Required SSGI shader failed; disabling the current shader cohort: {}", error.what());
		compilationComplete = false;
	}
	if (compilationComplete) {
		for (std::size_t i = 0; i < shaderInfos.size(); ++i)
			*shaderInfos[i].programPtr = std::move(compiledShaders[i]);
		for (auto& info : optionalShaderInfos) {
			try {
				*info.programPtr = compileShader(info);
			} catch (const std::exception& error) {
				logger::warn("Optional OCU shader failed; keeping native SSGI sampling: {}", error.what());
			}
		}
	} else {
		// A failed prewarm must not admit shaders from a different quality setting.
		for (auto& info : shaderInfos)
			*info.programPtr = nullptr;
	}

	recompileFlag = false;
	return compilationComplete;
}

bool ScreenSpaceGI::ShadersOK()
{
	if (!RequiredShadersOK())
		return false;

	const bool baseShadersOK = texNoise &&
	                           texWorkingDepth &&
	                           texPrevGeo &&
	                           texNormal && texNormal->srv && uavNormal[0] &&
	                           texAo[0] &&
	                           texAo[1] &&
	                           texAccumFrames[0] &&
	                           texAccumFrames[1];

	const float centerScale = ResolveFoveatedSharedMaskScale(settings);
	const bool foveatedSsgiActive = IsRuntimeFoveatedActive(settings);
	const bool runtimeGIActive = !foveatedSsgiActive && IsGIActive();
	const bool fullGIShadersOK = !runtimeGIActive ||
	                             (texRadiance &&
									 uavNormal[1] && uavNormal[2] && uavNormal[3] && uavNormal[4] &&
									 texRadianceTemp &&
									 texIlY[0] &&
									 texIlY[1] &&
									 texIlCoCg[0] &&
									 texIlCoCg[1] &&
									 texGiSpecular[0] &&
									 texGiSpecular[1]);

	const bool centerAOShadersOK = static_cast<bool>(texCenterAo);
	const bool centerGIShadersOK = !runtimeGIActive ||
	                               (texCenterIlY &&
									   texCenterIlCoCg &&
									   texCenterGiSpecular);
	const bool centerMaskActive = foveatedSsgiActive && centerScale > 0.0f;

	if (!centerMaskActive)
		return baseShadersOK && fullGIShadersOK;

	return baseShadersOK && fullGIShadersOK && centerAOShadersOK && centerGIShadersOK;
}

bool ScreenSpaceGI::RequiredShadersOK() const
{
	const bool baseShadersOK = prefilterDepthsCompute &&
	                           prefilterNormalAOOnlyCompute &&
	                           radianceDisoccAOOnlyCompute &&
	                           giAOOnlyCompute &&
	                           upsampleAOOnlyCompute &&
	                           (!REL::Module::IsVR() || stereoSyncAOOnlyCompute);
	const float centerScale = ResolveFoveatedSharedMaskScale(settings);
	const bool foveatedSsgiActive = IsRuntimeFoveatedActive(settings);
	const bool runtimeGIActive = !foveatedSsgiActive && IsGIActive();
	const bool fullGIShadersOK = !runtimeGIActive ||
	                             (prefilterRadianceCompute &&
									 prefilterNormalCompute &&
									 radianceDisoccCompute &&
									 giCompute &&
									 blurCompute &&
									 upsampleCompute &&
									 (!REL::Module::IsVR() || stereoSyncCompute));
	const bool centerMaskActive = foveatedSsgiActive && centerScale > 0.0f;
	if (!centerMaskActive)
		return baseShadersOK && fullGIShadersOK;

	const bool centerAOShadersOK = centerGIMaskedAOOnlyCompute &&
	                               centerBlendAOOnlyCompute &&
	                               (!REL::Module::IsVR() || centerStereoSyncAOOnlyCompute);
	const bool centerGIShadersOK = !runtimeGIActive ||
	                               (centerGIMaskedCompute &&
									   centerBlendCompute &&
									   (!REL::Module::IsVR() || centerStereoSyncCompute));
	return baseShadersOK && fullGIShadersOK && centerAOShadersOK && centerGIShadersOK;
}

bool ScreenSpaceGI::PrewarmShaders(Util::ShaderCompileTiming* a_timing)
{
	if ((recompileFlag || !RequiredShadersOK()) &&
		!CompileComputeShaders(a_timing)) {
		return false;
	}
	return RequiredShadersOK();
}

void ScreenSpaceGI::UpdateSB()
{
	float2 res = { (float)texWorkingDepth->desc.Width, (float)texWorkingDepth->desc.Height };
	float2 dynres = GetHardenedSsgiFrameDim(res);
	dynres.x = std::clamp(dynres.x, 1.0f, res.x);
	dynres.y = std::clamp(dynres.y, 1.0f, res.y);
	const bool isVR = REL::Module::IsVR();
	const float centerMaskScale = ResolveFoveatedSharedMaskScale(settings);

	static float4x4 prevInvView[2] = {};

	SSGICB& data = ssgiCBData;
	data = {};
	{
		const bool useUnjitteredCamera = isVR;

		for (int eyeIndex = 0; eyeIndex < (1 + isVR); ++eyeIndex) {
			float proj11;
			float proj22;
			float projOffsetX = 0.0f;
			float projOffsetY = 0.0f;
			float4x4 currentInvView;

			if (useUnjitteredCamera) {
				const auto& projUnjittered = globals::game::frameBufferCached.GetCameraProjUnjittered(eyeIndex);
				proj11 = projUnjittered._11;
				proj22 = projUnjittered._22;
				projOffsetX = projUnjittered._13;
				projOffsetY = projUnjittered._23;
				// Match SSGICB's column-major storage to the frame buffer's row-major layout.
				currentInvView = globals::game::frameBufferCached.GetCameraViewInverse(eyeIndex).Transpose();
			} else {
				const auto eye = Util::GetCameraData(eyeIndex);
				proj11 = eye.projMat(0, 0);
				proj22 = eye.projMat(1, 1);
				currentInvView = eye.viewMat.Invert();
			}

			data.PrevInvViewMat[eyeIndex] = prevInvView[eyeIndex];
			const auto screenToView = Util::ProjectionMath::MakeScreenToView(proj11, proj22, projOffsetX, projOffsetY, isVR);
			data.NDCToViewMul[eyeIndex] = { screenToView.mulX, screenToView.mulY };
			data.NDCToViewAdd[eyeIndex] = { screenToView.addX, screenToView.addY };

			prevInvView[eyeIndex] = currentInvView;
		}

		data.TexDim = res;
		data.RcpTexDim = float2(1.0f) / res;
		data.FrameDim = dynres;
		data.RcpFrameDim = float2(1.0f) / dynres;
		data.AOOutputResolved = IsRuntimeFoveatedActive(settings);

		data.NumSlices = settings.NumSlices;
		data.NumSteps = settings.NumSteps;
		data.MinScreenRadius = settings.MinScreenRadius * dynres.x;

		data.EffectRadius = std::max(settings.AORadius, settings.GIRadius);
		const float safeEffectRadius = std::max(data.EffectRadius, 1e-3f);
		data.EffectRadius = safeEffectRadius;
		data.AORadius = settings.AORadius / safeEffectRadius;
		data.GIRadius = settings.GIRadius / safeEffectRadius;
		data.Thickness = settings.Thickness;
		const float fadeNear = std::isfinite(settings.DepthFadeRange.x) ? std::max(0.0f, settings.DepthFadeRange.x) : 4e4f;
		const float fadeFar = std::isfinite(settings.DepthFadeRange.y) ? std::max(0.0f, settings.DepthFadeRange.y) : 5e4f;
		const float depthFadeStart = std::min(fadeNear, fadeFar);
		const float depthFadeEnd = std::max(fadeNear, fadeFar);
		data.DepthFadeRange = { depthFadeStart, depthFadeEnd };
		const float depthFadeSpan = std::max(depthFadeEnd - depthFadeStart, 1.0f);
		data.DepthFadeScaleConst = 1.0f / depthFadeSpan;

		data.GISaturation = settings.GISaturation;
		data.GIDistanceCompensation = settings.GIDistanceCompensation;
		data.GICompensationMaxDist = settings.AORadius;

		data.AOPower = std::isfinite(settings.AOPower) ? std::clamp(settings.AOPower, 0.0f, 6.0f) : 1.0f;
		data.GIStrength = settings.GIStrength;

		data.DepthDisocclusion = settings.DepthDisocclusion;
		data.NormalDisocclusion = settings.NormalDisocclusion;
		data.MaxAccumFrames = std::clamp(settings.MaxAccumFrames, 1u, 64u);
		data.BlurRadius = settings.BlurRadius;
		data.DistanceNormalisation = settings.DistanceNormalisation;
		data.VRCullDistance = isVR && std::isfinite(settings.VRCullDistance) ? ClampVRCullDistance(settings.VRCullDistance) : 0.0f;
		data.CenterFullResMaskScale = centerMaskScale;
		data.CenterFullResMaskHorizontalScale = GetSharedUpscalingCenterMaskHorizontalScale();
		data.CenterFullResMaskFeather = GetSharedUpscalingCenterMaskFeather();
		auto centerOffsets = GetSharedUpscalingMaskOffsetsForSsgi();
		data.CenterFullResMaskOffsets = { centerOffsets[0].x, centerOffsets[0].y, centerOffsets[1].x, centerOffsets[1].y };
		data.CenterDispatchOffsetX = 0.0f;
		data.CenterDispatchOffsetY = 0.0f;
		data.CenterDispatchSizeX = dynres.x;
		data.CenterDispatchSizeY = dynres.y;
	}

	ssgiCB->Update(data);
}

void ScreenSpaceGI::SyncVanillaSSAO()
{
	const bool reverseDepth = globals::features::reverseZ.IsActive();
	if (!reverseDepth && (!loaded || !globals::shaderCache || !globals::shaderCache->IsEnabled()))
		return;
	if (REL::Module::IsVR())
		settings.EnableVanillaSSAO = false;
	const bool enableVanillaSSAO = !reverseDepth && settings.EnableVanillaSSAO;
	if (auto* setting = RE::GetINISetting("bSAOEnable:Display"); setting && setting->data.b != enableVanillaSSAO)
		setting->data.b = enableVanillaSSAO;
	if (auto* imageSpaceManager = RE::ImageSpaceManager::GetSingleton()) {
		GET_INSTANCE_MEMBER(BSImagespaceShaderISSAOBlurH, imageSpaceManager);
		// Native SSAO reconstructs standard depth, even when SSGI is not loaded.
		if (auto* sao = BSImagespaceShaderISSAOBlurH; sao && sao->enableSAO != enableVanillaSSAO)
			sao->enableSAO = enableVanillaSSAO;
	}
}

void ScreenSpaceGI::DrawSSGI()
{
	const bool wasEnabled = settings.Enabled;
	runtimeToggle.Apply(settings.Enabled, globals::state);
	ClearScreenSpaceGIProfilerTimersIfDisabled(wasEnabled, settings);
	ocuEffectActive.store(false, std::memory_order_relaxed);
	ocuEffectStatus.store(settings.ExperimentalOCUEffectFoveation ? "Native sampling: SSGI pass not active" : "OCU peripheral sampling disabled", std::memory_order_relaxed);
	ApplyPlatformSettingOverrides(settings);
	SyncResolvedSharedMaskScale(settings);

	auto context = globals::d3d::context;
	if (!context)
		return;
	const bool isVR = REL::Module::IsVR();
	const int resolutionMode = ClampResolutionMode(settings.ResolutionMode);
	const float centerScale = ResolveFoveatedSharedMaskScale(settings);
	const bool foveatedSsgiActive = IsRuntimeFoveatedActive(settings);

	const auto location = LocationContext::Get();
	const bool allowAOSpace = LocationContext::AllowsInteriorOnly(settings.AOInteriorsOnly, location);
	const bool allowILSpace = LocationContext::AllowsInteriorOnly(settings.ILInteriorsOnly, location);
	const bool runILPath = !foveatedSsgiActive && IsGIActive() && allowILSpace;
	const bool temporalEnabled = !foveatedSsgiActive && settings.EnableTemporalDenoiser;
	const bool runRadianceDisoccPass = !foveatedSsgiActive && (runILPath || temporalEnabled);
	const bool runPrefilterRadiancePass = runILPath;
	const bool blurEnabled = !foveatedSsgiActive && settings.EnableBlur && runILPath;
	const bool ssgiOutputNeeded = allowAOSpace || runILPath;
	const bool vrStereoSyncEnabled = isVR && settings.EnableStereoSync;
	const bool vrStereoReprojectEnabled = vrStereoSyncEnabled && settings.UseStereoReproject;
	ID3D11ComputeShader* activeRadianceDisoccCompute = nullptr;
	ID3D11ComputeShader* activeGICompute = nullptr;
	ID3D11ComputeShader* activeCenterGICompute = nullptr;
	ID3D11ComputeShader* activeCenterBlendCompute = nullptr;
	ID3D11ComputeShader* activeUpsampleCompute = nullptr;
	ID3D11ComputeShader* activeStereoSyncCompute = nullptr;
	ID3D11ComputeShader* activeStereoReprojectGICompute = nullptr;
	ID3D11ComputeShader* activeReprojectCompute = nullptr;
	ID3D11ComputeShader* activeCenterStereoSyncCompute = nullptr;
	auto refreshActiveShaders = [&]() {
		activeRadianceDisoccCompute = runILPath ? radianceDisoccCompute.get() : radianceDisoccAOOnlyCompute.get();
		activeGICompute = runILPath ? giCompute.get() : giAOOnlyCompute.get();
		activeStereoReprojectGICompute = runILPath ? giEye0OnlyCompute.get() : giAOOnlyEye0OnlyCompute.get();
		activeCenterGICompute = runILPath ? centerGIMaskedCompute.get() : centerGIMaskedAOOnlyCompute.get();
		activeCenterBlendCompute = runILPath ? centerBlendCompute.get() : centerBlendAOOnlyCompute.get();
		activeUpsampleCompute = runILPath ? upsampleCompute.get() : upsampleAOOnlyCompute.get();
		activeStereoSyncCompute = runILPath ? stereoSyncCompute.get() : stereoSyncAOOnlyCompute.get();
		activeReprojectCompute = runILPath ? reprojectCompute.get() : reprojectAOOnlyCompute.get();
		activeCenterStereoSyncCompute = runILPath ? centerStereoSyncCompute.get() : centerStereoSyncAOOnlyCompute.get();
	};
	refreshActiveShaders();
	const bool stereoReprojectBaseEnabled =
		vrStereoReprojectEnabled && !foveatedSsgiActive && ssgiOutputNeeded && (!runILPath || !settings.EnableExperimentalSpecularGI);
	const bool useStereoReproject = stereoReprojectBaseEnabled && activeStereoReprojectGICompute && activeReprojectCompute;
	const bool stereoSyncBaseEnabled = vrStereoSyncEnabled && !foveatedSsgiActive && ssgiOutputNeeded && !useStereoReproject;
	static uint lastFrameAoTexIdx = 0;
	static uint lastFrameGITexIdx = 0;
	static uint lastFrameAccumTexIdx = 0;
	static bool skippedLastFrame = false;

	auto resetHistoryState = [&](const char* a_reason) {
		lastFrameAoTexIdx = 0;
		lastFrameGITexIdx = 0;
		lastFrameAccumTexIdx = 0;
		outputAoIdx = 0;
		outputIlIdx = 0;

		FLOAT clr[4] = { 0.f, 0.f, 0.f, 0.f };
		auto clearUavIfValid = [&](auto& a_texture) {
			if (a_texture && a_texture->uav)
				context->ClearUnorderedAccessViewFloat(a_texture->uav.get(), clr);
		};
		clearUavIfValid(texAccumFrames[0]);
		clearUavIfValid(texAccumFrames[1]);
		// Both output sets stay zero throughout an idle interval.
		if (!idleOutputsCleared) {
			clearUavIfValid(texAo[0]);
			clearUavIfValid(texAo[1]);
			clearUavIfValid(texIlY[0]);
			clearUavIfValid(texIlY[1]);
			clearUavIfValid(texIlCoCg[0]);
			clearUavIfValid(texIlCoCg[1]);
			clearUavIfValid(texGiSpecular[0]);
			clearUavIfValid(texGiSpecular[1]);
		}
		clearUavIfValid(texPrevGeo);
		logger::debug("SSGI history reset ({})", a_reason);
	};

	auto clearOutputsAndReturn = [&]() {
		skippedLastFrame = true;
		if (idleOutputsCleared)
			return;
		FLOAT clr[4] = { 0.f, 0.f, 0.f, 0.f };
		auto clearOutputIfValid = [&](auto& a_textureArray, uint a_index) {
			if (a_index < 2 && a_textureArray[a_index] && a_textureArray[a_index]->uav)
				context->ClearUnorderedAccessViewFloat(a_textureArray[a_index]->uav.get(), clr);
		};
		for (uint i = 0; i < 2; ++i) {
			clearOutputIfValid(texAo, i);
			clearOutputIfValid(texIlY, i);
			clearOutputIfValid(texIlCoCg, i);
			clearOutputIfValid(texGiSpecular, i);
		}
		idleOutputsCleared = true;
	};

	if (!(settings.Enabled && ssgiOutputNeeded) || globals::state->IsFlatWorldMapOpen()) {
		clearOutputsAndReturn();
		return;
	}

	static uint64_t lastModeSignature = 0;
	static bool hasModeSignature = false;
	if (!ssgiCB || !texWorkingDepth) {
		if (!skippedLastFrame)
			logger::warn("SSGI constants or depth resources unavailable; skipping frame.");
		clearOutputsAndReturn();
		return;
	}
	const uint modeCenterScaleMilli = static_cast<uint>(std::round(centerScale * 1000.0f));
	const uint modeCenterHorizontalScaleMilli = static_cast<uint>(std::round(GetSharedUpscalingCenterMaskHorizontalScale() * 1000.0f));
	UpdateSB();
	uint64_t modeSignature = 1469598103934665603ull;
	auto hashCombine = [&](uint64_t a_value) {
		modeSignature ^= a_value + 0x9e3779b97f4a7c15ull + (modeSignature << 6) + (modeSignature >> 2);
	};
	hashCombine(static_cast<uint64_t>(resolutionMode));
	hashCombine(static_cast<uint64_t>(ssgiCBData.FrameDim.x));
	hashCombine(static_cast<uint64_t>(ssgiCBData.FrameDim.y));
	hashCombine(static_cast<uint64_t>(Util::GetTemporal()));
	hashCombine(static_cast<uint64_t>(foveatedSsgiActive));
	hashCombine(static_cast<uint64_t>(settings.ExperimentalOCUEffectFoveation));
	hashCombine(static_cast<uint64_t>(modeCenterScaleMilli));
	if (modeCenterScaleMilli > 0) {
		hashCombine(static_cast<uint64_t>(modeCenterHorizontalScaleMilli));
		const auto modeCenterOffsets = GetSharedUpscalingMaskOffsetsForSsgi();
		hashCombine(static_cast<uint64_t>(QuantizeCenterOffset(modeCenterOffsets[0].x)));
		hashCombine(static_cast<uint64_t>(QuantizeCenterOffset(modeCenterOffsets[0].y)));
		if (isVR) {
			hashCombine(static_cast<uint64_t>(QuantizeCenterOffset(modeCenterOffsets[1].x)));
			hashCombine(static_cast<uint64_t>(QuantizeCenterOffset(modeCenterOffsets[1].y)));
		}
	}
	hashCombine(static_cast<uint64_t>(runILPath));
	hashCombine(static_cast<uint64_t>(temporalEnabled));
	hashCombine(static_cast<uint64_t>(blurEnabled));
	hashCombine(static_cast<uint64_t>(settings.EnableExperimentalSpecularGI));
	hashCombine(static_cast<uint64_t>(settings.UseStereoReproject));
	hashCombine(static_cast<uint64_t>(allowAOSpace));
	hashCombine(static_cast<uint64_t>(allowILSpace));
	hashCombine(static_cast<uint64_t>(vrStereoSyncEnabled));
	const bool modeSignatureChanged = !hasModeSignature || modeSignature != lastModeSignature;
	if (modeSignatureChanged) {
		lastModeSignature = modeSignature;
		hasModeSignature = true;
	}
	if (recompileFlag) {
		ClearShaderCache();
		refreshActiveShaders();
		clearOutputsAndReturn();
		return;
	}

	if (!ShadersOK()) {
		if (!skippedLastFrame)
			logger::warn("SSGI shader set incomplete for current runtime mode; skipping frame.");
		clearOutputsAndReturn();
		return;
	}

	const bool centerAOShadersReady = texCenterAo &&
	                                  centerGIMaskedAOOnlyCompute &&
	                                  centerBlendAOOnlyCompute;
	const bool centerGIShadersReady = !runILPath ||
	                                  (texCenterIlY &&
										  texCenterIlCoCg &&
										  texCenterGiSpecular &&
										  centerGIMaskedCompute &&
										  centerBlendCompute);
	const bool centerShadersReady = centerAOShadersReady && centerGIShadersReady;
	const bool centerMaskEnabled = centerShadersReady &&
	                               foveatedSsgiActive &&
	                               (centerScale > 0.0f);
	const bool stereoSyncCenterEnabled = vrStereoSyncEnabled && centerMaskEnabled && ssgiOutputNeeded;
	const bool centerBlendNeeded = centerMaskEnabled && (centerScale < 0.99f);
	const bool centerDirectWrite = centerMaskEnabled && !centerBlendNeeded;

	auto requireActiveShader = [&](bool a_needed, ID3D11ComputeShader* a_shader, const char* a_name) {
		if (!a_needed)
			return true;
		if (a_shader)
			return true;
		logger::warn("SSGI runtime shader missing ({}); skipping frame.", a_name);
		clearOutputsAndReturn();
		return false;
	};
	auto activePrefilterNormalCompute = runILPath ? prefilterNormalCompute.get() : prefilterNormalAOOnlyCompute.get();
	if (!requireActiveShader(!foveatedSsgiActive, activePrefilterNormalCompute, "prefilterNormal(active)") ||
		!requireActiveShader(runRadianceDisoccPass, activeRadianceDisoccCompute, "radianceDisocc(active)") ||
		!requireActiveShader(!foveatedSsgiActive, activeGICompute, "gi(active)") ||
		!requireActiveShader(blurEnabled, blurCompute.get(), "blur") ||
		!requireActiveShader(stereoSyncBaseEnabled, activeStereoSyncCompute, "stereoSync(active)") ||
		!requireActiveShader((resolutionMode != 0) && !centerDirectWrite && !foveatedSsgiActive, activeUpsampleCompute, "upsample(active)") ||
		!requireActiveShader(centerMaskEnabled, activeCenterGICompute, "centerGI(active)") ||
		!requireActiveShader(stereoSyncCenterEnabled, activeCenterStereoSyncCompute, "centerStereoSync(active)") ||
		!requireActiveShader(centerBlendNeeded, activeCenterBlendCompute, "centerBlend(active)")) {
		return;
	}

	// Keep pending resets until the active shader path can consume fresh history.
	const bool historyResetQueued = queuedResetHistory.exchange(false, std::memory_order_acq_rel);
	if (modeSignatureChanged)
		resetHistoryState("runtime mode switch");
	else if (skippedLastFrame)
		resetHistoryState("output resumed");
	else if (historyResetQueued)
		resetHistoryState("history reset requested");
	skippedLastFrame = false;
	idleOutputsCleared = false;
	CS_GPU_PASS("ScreenSpaceGI::SSGI");

	uint inputAoTexIdx = lastFrameAoTexIdx;
	uint inputGITexIdx = lastFrameGITexIdx;

	//////////////////////////////////////////////////////

	auto renderer = globals::game::renderer;
	auto rts = renderer->GetRuntimeData().renderTargets;
	auto deferred = globals::deferred;

	const float2 size = ssgiCBData.FrameDim;
	auto resolution = std::array{ (uint)size.x, (uint)size.y };
	auto resChoices = std::array{
		resolution, std::array{ resolution[0] >> 1, resolution[1] >> 1 }, std::array{ resolution[0] >> 2, resolution[1] >> 2 }
	};
	auto internalRes = resChoices[resolutionMode];
	using DispatchRect = CenterDispatchRect;
	auto centerOffsets = GetSharedUpscalingMaskOffsetsForSsgi();
	const float centerHorizontalScale = GetSharedUpscalingCenterMaskHorizontalScale();
	const float centerFeather = GetSharedUpscalingCenterMaskFeather();

	auto buildCenterDispatchRect = [&](uint a_eyeIndex) -> DispatchRect {
		DispatchRect rect{};
		const uint frameWidth = resolution[0];
		const uint frameHeight = resolution[1];
		if (frameWidth == 0 || frameHeight == 0)
			return rect;

		uint eyeMinX = 0;
		uint eyeMaxX = frameWidth;
		if (isVR) {
			const uint midX = frameWidth >> 1;
			if (a_eyeIndex == 0) {
				eyeMinX = 0;
				eyeMaxX = midX;
			} else {
				eyeMinX = midX;
				eyeMaxX = frameWidth;
			}
		}

		const uint eyeWidth = (eyeMaxX > eyeMinX) ? (eyeMaxX - eyeMinX) : 0;
		if (eyeWidth == 0)
			return rect;

		const float2 centerOffset = centerOffsets[a_eyeIndex];
		const auto bounds = FoveatedCommon::BuildCenteredDispatchBounds(eyeMinX, eyeMaxX, frameHeight, centerScale, centerOffset.x, centerOffset.y, centerFeather, centerHorizontalScale);
		const int minX = bounds.minX;
		const int maxX = bounds.maxX;
		const int minY = bounds.minY;
		const int maxY = bounds.maxY;

		if (maxX <= minX || maxY <= minY)
			return rect;

		rect.x = static_cast<uint>(minX);
		rect.y = static_cast<uint>(minY);
		rect.width = static_cast<uint>(maxX - minX);
		rect.height = static_cast<uint>(maxY - minY);
		return rect;
	};

	auto& cache = centerRectCache;
	const float centerScaleDelta = cache.scale - centerScale;
	const bool centerCacheDirty =
		cache.frameWidth != resolution[0] ||
		cache.frameHeight != resolution[1] ||
		cache.isVR != isVR ||
		cache.feather != centerFeather ||
		(centerScaleDelta < 0.0f ? -centerScaleDelta : centerScaleDelta) > 1e-6f ||
		std::abs(cache.horizontalScale - centerHorizontalScale) > 1e-6f ||
		std::abs(cache.centerOffsets[0].x - centerOffsets[0].x) > 1e-6f ||
		std::abs(cache.centerOffsets[0].y - centerOffsets[0].y) > 1e-6f ||
		(isVR && (std::abs(cache.centerOffsets[1].x - centerOffsets[1].x) > 1e-6f ||
					 std::abs(cache.centerOffsets[1].y - centerOffsets[1].y) > 1e-6f));
	if (centerCacheDirty) {
		cache.frameWidth = resolution[0];
		cache.frameHeight = resolution[1];
		cache.isVR = isVR;
		cache.scale = centerScale;
		cache.feather = centerFeather;
		cache.horizontalScale = centerHorizontalScale;
		cache.centerOffsets = centerOffsets;
		cache.rects[0] = buildCenterDispatchRect(0);
		cache.rects[1] = isVR ? buildCenterDispatchRect(1) : DispatchRect{};
	}

	auto forEachCenterRect = [&](auto&& a_fn) {
		a_fn(cache.rects[0]);
		if (isVR)
			a_fn(cache.rects[1]);
	};

	auto dispatchCenterShader = [&](ID3D11ComputeShader* a_shader, std::string_view a_profileName) {
		CS_GPU_PASS_DYNAMIC(a_profileName);
		forEachCenterRect([&](const DispatchRect& rect) {
			if (rect.width == 0 || rect.height == 0)
				return;

			ssgiCBData.CenterDispatchOffsetX = static_cast<float>(rect.x);
			ssgiCBData.CenterDispatchOffsetY = static_cast<float>(rect.y);
			ssgiCBData.CenterDispatchSizeX = static_cast<float>(rect.width);
			ssgiCBData.CenterDispatchSizeY = static_cast<float>(rect.height);
			ssgiCB->Update(ssgiCBData);
			ID3D11Buffer* centerCb = ssgiCB->CB();
			context->CSSetConstantBuffers(1, 1, &centerCb);

			context->CSSetShader(a_shader, nullptr, 0);
			context->Dispatch((rect.width + 7u) >> 3, (rect.height + 7u) >> 3, 1);
		});
	};

	auto copyTextureRects = [&](ID3D11Resource* a_dst, ID3D11Resource* a_src) {
		forEachCenterRect([&](const DispatchRect& rect) {
			if (rect.width == 0 || rect.height == 0)
				return;
			D3D11_BOX srcBox{
				rect.x,
				rect.y,
				0u,
				rect.x + rect.width,
				rect.y + rect.height,
				1u
			};
			context->CopySubresourceRegion(a_dst, 0, rect.x, rect.y, 0, a_src, 0, &srcBox);
		});
	};

	std::array<ID3D11ShaderResourceView*, 11> srvs = { nullptr };
	std::array<ID3D11UnorderedAccessView*, 6> uavs = { nullptr };
	std::array<ID3D11SamplerState*, 2> samplers = { pointClampSampler.get(), linearClampSampler.get() };
	auto cb = ssgiCB->CB();

	auto resetViews = [&]() {
		srvs.fill(nullptr);
		uavs.fill(nullptr);

		context->CSSetShaderResources(0, (uint)srvs.size(), srvs.data());
		context->CSSetUnorderedAccessViews(0, (uint)uavs.size(), uavs.data(), nullptr);
	};

	auto runStereoSync = [&](ID3D11ComputeShader* a_shader, bool a_centerOnly, std::string_view a_profileName) {
		const uint dstAoIdx = !inputAoTexIdx;
		const uint dstGITexIdx = !inputGITexIdx;

		resetViews();
		srvs.at(0) = texWorkingDepth->srv.get();
		srvs.at(1) = texAo[inputAoTexIdx]->srv.get();
		if (runILPath) {
			srvs.at(2) = texIlY[inputGITexIdx]->srv.get();
			srvs.at(3) = texIlCoCg[inputGITexIdx]->srv.get();
		}

		uavs.at(0) = texAo[dstAoIdx]->uav.get();
		if (runILPath) {
			uavs.at(1) = texIlY[dstGITexIdx]->uav.get();
			uavs.at(2) = texIlCoCg[dstGITexIdx]->uav.get();
		}

		context->CSSetShaderResources(0, (uint)srvs.size(), srvs.data());
		context->CSSetUnorderedAccessViews(0, (uint)uavs.size(), uavs.data(), nullptr);
		if (a_centerOnly) {
			dispatchCenterShader(a_shader, a_profileName);
			resetViews();
			copyTextureRects(texAo[inputAoTexIdx]->resource.get(), texAo[dstAoIdx]->resource.get());
			if (runILPath) {
				copyTextureRects(texIlY[inputGITexIdx]->resource.get(), texIlY[dstGITexIdx]->resource.get());
				copyTextureRects(texIlCoCg[inputGITexIdx]->resource.get(), texIlCoCg[dstGITexIdx]->resource.get());
			}
			return;
		}

		context->CSSetShader(a_shader, nullptr, 0);
		{
			CS_GPU_PASS_DYNAMIC(a_profileName);
			context->Dispatch((internalRes[0] + 7u) >> 3, (internalRes[1] + 7u) >> 3, 1);
		}

		inputAoTexIdx = dstAoIdx;
		lastFrameAoTexIdx = inputAoTexIdx;
		if (runILPath) {
			// View-dependent specular stays in its own eye; align its ping-pong
			// identity with the synchronized AO without copying GPU pixels.
			std::swap(texGiSpecular[0], texGiSpecular[1]);
			inputGITexIdx = dstGITexIdx;
			lastFrameGITexIdx = inputGITexIdx;
		}
	};

	//////////////////////////////////////////////////////

	context->CSSetConstantBuffers(1, 1, &cb);
	Util::BindGlobalConstantBuffersForCS(context);
	context->CSSetSamplers(0, (uint)samplers.size(), samplers.data());

	auto* sceneDepth = Util::GetCurrentSceneDepthSRV();
	// prefilter depths
	{
		srvs.at(0) = sceneDepth;
		for (int i = 0; i < 5; ++i)
			uavs.at(i) = uavWorkingDepth[i].get();

		context->CSSetShaderResources(0, (uint)srvs.size(), srvs.data());
		context->CSSetUnorderedAccessViews(0, (uint)uavs.size(), uavs.data(), nullptr);
		context->CSSetShader(prefilterDepthsCompute.get(), nullptr, 0);
		{
			CS_GPU_PASS("ScreenSpaceGI::PrefilterDepths");
			context->Dispatch((resolution[0] + 15) >> 4, (resolution[1] + 15) >> 4, 1);
		}
	}

	// fetch radiance and disocclusion (optional in AO-only + no temporal mode)
	if (runRadianceDisoccPass) {
		resetViews();
		srvs.at(0) = REX::W32::AsReal(runILPath ? rts[deferred->forwardRenderTargets[0]].SRV : nullptr);
		srvs.at(1) = texWorkingDepth->srv.get();
		srvs.at(2) = REX::W32::AsReal(rts[NORMALROUGHNESS].SRV);
		if (temporalEnabled) {
			srvs.at(3) = texPrevGeo->srv.get();
			srvs.at(4) = REX::W32::AsReal(rts[RE::RENDER_TARGET::kMOTION_VECTOR].SRV);
			srvs.at(5) = texAccumFrames[lastFrameAccumTexIdx]->srv.get();
			srvs.at(6) = texAo[inputAoTexIdx]->srv.get();
			if (runILPath) {
				srvs.at(7) = texIlY[inputGITexIdx]->srv.get();
				srvs.at(8) = texIlCoCg[inputGITexIdx]->srv.get();
				srvs.at(9) = texGiSpecular[inputAoTexIdx]->srv.get();
			}
		}
		srvs.at(10) = runILPath ? sceneDepth : nullptr;

		// AO-only temporal mode does not need radiance or IL history traffic.
		uavs.at(0) = runILPath ? texRadianceTemp->uav.get() : nullptr;
		if (temporalEnabled) {
			uavs.at(1) = texAccumFrames[!lastFrameAccumTexIdx]->uav.get();
			uavs.at(2) = texAo[!inputAoTexIdx]->uav.get();
			if (runILPath) {
				uavs.at(3) = texIlY[!inputGITexIdx]->uav.get();
				uavs.at(4) = texIlCoCg[!inputGITexIdx]->uav.get();
				uavs.at(5) = texGiSpecular[!inputAoTexIdx]->uav.get();
			}
		}

		context->CSSetShaderResources(0, (uint)srvs.size(), srvs.data());
		context->CSSetUnorderedAccessViews(0, (uint)uavs.size(), uavs.data(), nullptr);
		context->CSSetShader(activeRadianceDisoccCompute, nullptr, 0);
		{
			CS_GPU_PASS("ScreenSpaceGI::RadianceDisocc");
			context->Dispatch((internalRes[0] + 7u) >> 3, (internalRes[1] + 7u) >> 3, 1);
		}

		// Prefilter radiance texture only when GI is enabled.
		if (runPrefilterRadiancePass) {
			// radianceDisocc wrote mip 0 directly to texRadianceTemp above.
			resetViews();
			srvs.at(0) = texRadianceTemp->srv.get();
			uavs.at(0) = uavRadiance[0].get();  // Mip 0
			uavs.at(1) = uavRadiance[1].get();  // Mip 1
			uavs.at(2) = uavRadiance[2].get();  // Mip 2
			uavs.at(3) = uavRadiance[3].get();  // Mip 3
			uavs.at(4) = uavRadiance[4].get();  // Mip 4

			context->CSSetShaderResources(0, 1, srvs.data());
			context->CSSetUnorderedAccessViews(0, 5, uavs.data(), nullptr);
			context->CSSetShader(prefilterRadianceCompute.get(), nullptr, 0);
			{
				CS_GPU_PASS("ScreenSpaceGI::PrefilterRadiance");
				context->Dispatch((internalRes[0] + 15u) >> 4, (internalRes[1] + 15u) >> 4, 1);
			}
		}

		inputAoTexIdx = !inputAoTexIdx;
		inputGITexIdx = !inputGITexIdx;
		if (temporalEnabled)
			lastFrameAccumTexIdx = !lastFrameAccumTexIdx;
	}

	// Prefilter normals for the regular AO/GI path.
	if (!foveatedSsgiActive) {
		resetViews();
		srvs.at(0) = REX::W32::AsReal(rts[NORMALROUGHNESS].SRV);
		uavs.at(0) = uavNormal[0].get();
		if (runILPath) {
			uavs.at(1) = uavNormal[1].get();
			uavs.at(2) = uavNormal[2].get();
			uavs.at(3) = uavNormal[3].get();
			uavs.at(4) = uavNormal[4].get();
		}

		context->CSSetShaderResources(0, 1, srvs.data());
		context->CSSetUnorderedAccessViews(0, runILPath ? 5u : 1u, uavs.data(), nullptr);
		context->CSSetShader(activePrefilterNormalCompute, nullptr, 0);
		{
			CS_GPU_PASS("ScreenSpaceGI::PrefilterNormals");
			context->Dispatch((internalRes[0] + 15u) >> 4, (internalRes[1] + 15u) >> 4, 1);
		}
	}

	// GI
	if (!foveatedSsgiActive) {
		resetViews();
		srvs.at(0) = texWorkingDepth->srv.get();
		srvs.at(1) = REX::W32::AsReal(rts[NORMALROUGHNESS].SRV);
		srvs.at(2) = runILPath ? texRadiance->srv.get() : nullptr;
		srvs.at(3) = texNoise->srv.get();
		if (temporalEnabled) {
			srvs.at(4) = texAccumFrames[lastFrameAccumTexIdx]->srv.get();
			srvs.at(5) = texAo[inputAoTexIdx]->srv.get();
			if (runILPath) {
				srvs.at(6) = texIlY[inputGITexIdx]->srv.get();
				srvs.at(7) = texIlCoCg[inputGITexIdx]->srv.get();
				srvs.at(8) = texGiSpecular[inputAoTexIdx]->srv.get();
			}
		}
		srvs.at(10) = texNormal->srv.get();

		uavs.at(0) = texAo[!inputAoTexIdx]->uav.get();
		if (runILPath) {
			uavs.at(1) = texIlY[!inputGITexIdx]->uav.get();
			uavs.at(2) = texIlCoCg[!inputGITexIdx]->uav.get();
			uavs.at(3) = texGiSpecular[!inputAoTexIdx]->uav.get();
		}
		uavs.at(4) = texPrevGeo->uav.get();

		context->CSSetShaderResources(0, (uint)srvs.size(), srvs.data());
		context->CSSetUnorderedAccessViews(0, (uint)uavs.size(), uavs.data(), nullptr);
		// Keep cross-eye reuse at native sample density; otherwise one eye could
		// import reduced peripheral samples into the other eye's protected center.
		auto effectShader = runILPath ? giOCUEffectCompute.get() : giAOOnlyOCUEffectCompute.get();
		const bool effectRequested = isVR && settings.ExperimentalOCUEffectFoveation &&
		                             !useStereoReproject && !stereoSyncBaseEnabled && ocuEffectCB && effectShader;
		const auto effectConstants = ocuEffectClient.ReadForFrame(globals::state->frameCount, effectRequested);
		bool useOCUEffect = effectConstants.Active();
		const char* effectStatus = "OCU peripheral sampling disabled";
		if (settings.ExperimentalOCUEffectFoveation) {
			if (useStereoReproject)
				effectStatus = "Native sampling: Stereo Reprojection is active";
			else if (stereoSyncBaseEnabled)
				effectStatus = "Native sampling: Stereo Sync is active";
			else if (!effectShader || !ocuEffectCB)
				effectStatus = "Native sampling: experimental shader or buffer unavailable";
			else {
				switch (ocuEffectClient.GetStatus()) {
				case OCUEffectFoveation::Client::Status::ProviderUnavailable:
					effectStatus = "Native sampling: compatible OCU runtime unavailable";
					break;
				case OCUEffectFoveation::Client::Status::QueryUnsupported:
					effectStatus = "Native sampling: OCU profile query unsupported";
					break;
				case OCUEffectFoveation::Client::Status::QueryFailed:
					effectStatus = "Native sampling: OCU profile query failed";
					break;
				case OCUEffectFoveation::Client::Status::ProfileDisabled:
					effectStatus = "Native sampling: OCU foveation profile is disabled";
					break;
				case OCUEffectFoveation::Client::Status::InvalidOrStale:
					effectStatus = "Native sampling: OCU profile is invalid or stale";
					break;
				case OCUEffectFoveation::Client::Status::Active:
					effectStatus = "OCU peripheral sampling active";
					break;
				default:
					break;
				}
			}
		}
		if (useOCUEffect) {
			try {
				ocuEffectCB->Update(effectConstants);
			} catch (const std::exception&) {
				useOCUEffect = false;
				effectStatus = "Native sampling: OCU constant update failed";
			}
		}
		context->CSSetShader(useOCUEffect ? effectShader : (useStereoReproject ? activeStereoReprojectGICompute : activeGICompute), nullptr, 0);
		{
			ScopedOCUEffectBuffer effectBuffer(context, useOCUEffect ? ocuEffectCB->CB() : nullptr);
			CS_GPU_PASS("ScreenSpaceGI::GI");
			context->Dispatch((internalRes[0] + 7u) >> 3, (internalRes[1] + 7u) >> 3, 1);
		}
		ocuEffectActive.store(useOCUEffect, std::memory_order_relaxed);
		ocuEffectStatus.store(effectStatus, std::memory_order_relaxed);

		inputAoTexIdx = !inputAoTexIdx;
		inputGITexIdx = !inputGITexIdx;
		lastFrameGITexIdx = inputGITexIdx;
		lastFrameAoTexIdx = inputAoTexIdx;
	}

	if (useStereoReproject) {
		resetViews();
		srvs.at(0) = texWorkingDepth->srv.get();
		srvs.at(1) = texAo[inputAoTexIdx]->srv.get();
		if (runILPath) {
			srvs.at(2) = texIlY[inputGITexIdx]->srv.get();
			srvs.at(3) = texIlCoCg[inputGITexIdx]->srv.get();
		}

		uavs.at(0) = texAo[!inputAoTexIdx]->uav.get();
		if (runILPath) {
			uavs.at(1) = texIlY[!inputGITexIdx]->uav.get();
			uavs.at(2) = texIlCoCg[!inputGITexIdx]->uav.get();
		}

		context->CSSetShaderResources(0, (uint)srvs.size(), srvs.data());
		context->CSSetUnorderedAccessViews(0, (uint)uavs.size(), uavs.data(), nullptr);
		context->CSSetShader(activeReprojectCompute, nullptr, 0);
		{
			CS_GPU_PASS("ScreenSpaceGI::Reproject");
			context->Dispatch((internalRes[0] + 7u) >> 3, (internalRes[1] + 7u) >> 3, 1);
		}

		inputAoTexIdx = !inputAoTexIdx;
		lastFrameAoTexIdx = inputAoTexIdx;
		if (runILPath) {
			inputGITexIdx = !inputGITexIdx;
			lastFrameGITexIdx = inputGITexIdx;
		}
	}

	// blur
	if (blurEnabled) {
		resetViews();
		srvs.at(0) = texWorkingDepth->srv.get();
		srvs.at(1) = REX::W32::AsReal(rts[NORMALROUGHNESS].SRV);
		srvs.at(2) = temporalEnabled ? texAccumFrames[lastFrameAccumTexIdx]->srv.get() : nullptr;
		srvs.at(3) = texIlY[inputGITexIdx]->srv.get();
		srvs.at(4) = texIlCoCg[inputGITexIdx]->srv.get();

		uavs.at(0) = temporalEnabled ? texAccumFrames[!lastFrameAccumTexIdx]->uav.get() : nullptr;
		uavs.at(1) = texIlY[!inputGITexIdx]->uav.get();
		uavs.at(2) = texIlCoCg[!inputGITexIdx]->uav.get();

		context->CSSetShaderResources(0, (uint)srvs.size(), srvs.data());
		context->CSSetUnorderedAccessViews(0, (uint)uavs.size(), uavs.data(), nullptr);
		context->CSSetShader(blurCompute.get(), nullptr, 0);
		{
			CS_GPU_PASS("ScreenSpaceGI::Blur");
			context->Dispatch((internalRes[0] + 7u) >> 3, (internalRes[1] + 7u) >> 3, 1);
		}

		inputGITexIdx = !inputGITexIdx;
		lastFrameGITexIdx = inputGITexIdx;
		if (temporalEnabled)
			lastFrameAccumTexIdx = !lastFrameAccumTexIdx;
	}

	if (stereoSyncBaseEnabled) {
		runStereoSync(activeStereoSyncCompute, false, "ScreenSpaceGI::StereoSync");
	}

	// upsample
	if (resolutionMode != 0 && !centerDirectWrite && !foveatedSsgiActive) {
		resetViews();
		srvs.at(0) = texWorkingDepth->srv.get();
		srvs.at(1) = texAo[inputAoTexIdx]->srv.get();
		if (runILPath) {
			srvs.at(2) = texIlY[inputGITexIdx]->srv.get();
			srvs.at(3) = texIlCoCg[inputGITexIdx]->srv.get();
			srvs.at(4) = texGiSpecular[inputAoTexIdx]->srv.get();
		}

		uavs.at(0) = texAo[!inputAoTexIdx]->uav.get();
		if (runILPath) {
			uavs.at(1) = texIlY[!inputGITexIdx]->uav.get();
			uavs.at(2) = texIlCoCg[!inputGITexIdx]->uav.get();
			uavs.at(3) = texGiSpecular[!inputAoTexIdx]->uav.get();
		}

		context->CSSetShaderResources(0, (uint)srvs.size(), srvs.data());
		context->CSSetUnorderedAccessViews(0, (uint)uavs.size(), uavs.data(), nullptr);
		context->CSSetShader(activeUpsampleCompute, nullptr, 0);
		{
			CS_GPU_PASS("ScreenSpaceGI::Upsample");
			context->Dispatch((resolution[0] + 7u) >> 3, (resolution[1] + 7u) >> 3, 1);
		}

		inputAoTexIdx = !inputAoTexIdx;
		inputGITexIdx = !inputGITexIdx;
	}

	// FOV-only center pass, optionally feathered into a cleared output.
	if (centerMaskEnabled) {
		if (foveatedSsgiActive) {
			FLOAT clr[4] = { 0.f, 0.f, 0.f, 0.f };
			const uint clearAoIdx = centerBlendNeeded ? inputAoTexIdx : !inputAoTexIdx;
			if (clearAoIdx < 2 && texAo[clearAoIdx] && texAo[clearAoIdx]->uav)
				context->ClearUnorderedAccessViewFloat(texAo[clearAoIdx]->uav.get(), clr);
		}

		{
			resetViews();
			srvs.at(0) = texWorkingDepth->srv.get();
			srvs.at(1) = REX::W32::AsReal(rts[NORMALROUGHNESS].SRV);
			srvs.at(2) = runILPath ? texRadiance->srv.get() : nullptr;
			srvs.at(3) = texNoise->srv.get();
			srvs.at(9) = REX::W32::AsReal(runILPath ? rts[deferred->forwardRenderTargets[0]].SRV : nullptr);
			srvs.at(10) = texNormal->srv.get();

			uavs.at(0) = centerBlendNeeded ? texCenterAo->uav.get() : texAo[!inputAoTexIdx]->uav.get();
			if (runILPath) {
				uavs.at(1) = centerBlendNeeded ? texCenterIlY->uav.get() : texIlY[!inputGITexIdx]->uav.get();
				uavs.at(2) = centerBlendNeeded ? texCenterIlCoCg->uav.get() : texIlCoCg[!inputGITexIdx]->uav.get();
			}
			const bool writeCenterSpecular = runILPath && settings.EnableExperimentalSpecularGI;
			uavs.at(3) = writeCenterSpecular ?
			                 (centerBlendNeeded ? texCenterGiSpecular->uav.get() : texGiSpecular[!inputAoTexIdx]->uav.get()) :
			                 nullptr;
			uavs.at(4) = texPrevGeo->uav.get();

			context->CSSetShaderResources(0, (uint)srvs.size(), srvs.data());
			context->CSSetUnorderedAccessViews(0, (uint)uavs.size(), uavs.data(), nullptr);
			dispatchCenterShader(activeCenterGICompute, "ScreenSpaceGI::CenterGI");
		}

		if (centerBlendNeeded) {
			resetViews();

			srvs.at(0) = texAo[inputAoTexIdx]->srv.get();
			srvs.at(4) = texCenterAo->srv.get();
			uavs.at(0) = texAo[!inputAoTexIdx]->uav.get();
			if (runILPath) {
				srvs.at(1) = texIlY[inputGITexIdx]->srv.get();
				srvs.at(2) = texIlCoCg[inputGITexIdx]->srv.get();
				srvs.at(3) = texGiSpecular[inputAoTexIdx]->srv.get();
				srvs.at(5) = texCenterIlY->srv.get();
				srvs.at(6) = texCenterIlCoCg->srv.get();
				srvs.at(7) = texCenterGiSpecular->srv.get();
				uavs.at(1) = texIlY[!inputGITexIdx]->uav.get();
				uavs.at(2) = texIlCoCg[!inputGITexIdx]->uav.get();
				uavs.at(3) = texGiSpecular[!inputAoTexIdx]->uav.get();
			}

			context->CSSetShaderResources(0, (uint)srvs.size(), srvs.data());
			context->CSSetUnorderedAccessViews(0, (uint)uavs.size(), uavs.data(), nullptr);
			dispatchCenterShader(activeCenterBlendCompute, "ScreenSpaceGI::CenterBlend");

			// Blend pass runs center-rect only; copy just those rects back into the full-frame source.
			resetViews();
			copyTextureRects(texAo[inputAoTexIdx]->resource.get(), texAo[!inputAoTexIdx]->resource.get());
			if (runILPath) {
				copyTextureRects(texIlY[inputGITexIdx]->resource.get(), texIlY[!inputGITexIdx]->resource.get());
				copyTextureRects(texIlCoCg[inputGITexIdx]->resource.get(), texIlCoCg[!inputGITexIdx]->resource.get());
				copyTextureRects(texGiSpecular[inputAoTexIdx]->resource.get(), texGiSpecular[!inputAoTexIdx]->resource.get());
			}
		} else {
			// Center pass wrote directly into the destination full-res buffers.
			inputAoTexIdx = !inputAoTexIdx;
			inputGITexIdx = !inputGITexIdx;
		}

		if (stereoSyncCenterEnabled) {
			runStereoSync(activeCenterStereoSyncCompute, true, "ScreenSpaceGI::CenterStereoSync");
		}
	}

	outputAoIdx = inputAoTexIdx;
	outputIlIdx = inputGITexIdx;

	// Apply split interior gating after the pipeline: AO and IL can now be gated independently.
	if (!allowAOSpace) {
		FLOAT clr[4] = { 0.f, 0.f, 0.f, 0.f };
		context->ClearUnorderedAccessViewFloat(texAo[outputAoIdx]->uav.get(), clr);
	}
	if (!allowILSpace && IsGIActive()) {
		FLOAT clr[4] = { 0.f, 0.f, 0.f, 0.f };
		context->ClearUnorderedAccessViewFloat(texIlY[outputIlIdx]->uav.get(), clr);
		context->ClearUnorderedAccessViewFloat(texIlCoCg[outputIlIdx]->uav.get(), clr);
		context->ClearUnorderedAccessViewFloat(texGiSpecular[outputAoIdx]->uav.get(), clr);
	}

	// cleanup
	resetViews();

	samplers.fill(nullptr);
	cb = nullptr;

	context->CSSetConstantBuffers(1, 1, &cb);
	context->CSSetSamplers(0, (uint)samplers.size(), samplers.data());
	context->CSSetShader(nullptr, nullptr, 0);
}
