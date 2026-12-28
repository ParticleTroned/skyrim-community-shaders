#include "SubsurfaceScattering.h"

#include "Menu/SettingsPage.h"
#include "Upscaling/NeuralRendering/CharacterActorPolicy.h"
#include "Utils/GeometryBounds.h"
#include "Utils/UI.h"

#include "Deferred.h"
#include "Features/Upscaling.h"
#include "GpuPass.h"
#include "ShaderCache.h"
#include "State.h"
#include "Utils/D3D.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <stdexcept>

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(SubsurfaceScattering::DiffusionProfile,
	BlurRadius, Thickness, Strength, Falloff)

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	SubsurfaceScattering::Settings,
	EnableSubsurfaceScattering,
	EnableCharacterLighting,
	CharacterLightingStrength,
	SSMode,
	BaseProfile,
	HumanProfile,
	BurleySamples,
	MeanFreePathBase,
	MeanFreePathHuman,
	HumanMaleSSSIntensity,
	HumanMaleSSSSaturation,
	HumanMaleSSSBrightness,
	HumanMaleSSSBaseSaturation,
	HumanFemaleSSSIntensity,
	HumanFemaleSSSSaturation,
	HumanFemaleSSSBrightness,
	HumanFemaleSSSBaseSaturation)

namespace
{
	constexpr float kHumanSkinControlMin = 0.0f;
	constexpr float kHumanSkinControlMax = 2.0f;
	constexpr uint32_t kBlurHorizontalTempAllocationRetryFrames = 120;

	SubsurfaceScattering::Settings ReadSettingsWithDefaults(const json& a_json)
	{
		// Partial profiles need their enclosing base/human defaults, including runtime blur radii.
		json merged = SubsurfaceScattering::Settings{};
		merged.update(a_json, true);
		return merged.get<SubsurfaceScattering::Settings>();
	}

	template <class TNPC>
	auto IsFemaleImpl(TNPC* npc, int) -> decltype(npc->IsFemale(), bool{})
	{
		return npc->IsFemale();
	}

	template <class TNPC>
	auto IsFemaleImpl(TNPC* npc, long) -> decltype(npc->GetSex(), bool{})
	{
		return static_cast<uint32_t>(npc->GetSex()) != 0;
	}

	inline bool GetNPCIsFemale(RE::TESNPC* npc)
	{
		return npc ? IsFemaleImpl(npc, 0) : false;
	}

	inline float ClampHumanSkinControl(float a_value)
	{
		return std::clamp(a_value, kHumanSkinControlMin, kHumanSkinControlMax);
	}

	void DrawHumanSkinControls(
		const char* a_sectionTitle,
		float& a_intensity,
		float& a_saturation,
		float& a_brightness,
		float& a_baseSaturation)
	{
		MenuUI::SectionPanelScope sectionPanels;
		MenuUI::SectionHeading(a_sectionTitle);
		ImGui::PushID(a_sectionTitle);
		Util::Widgets::SliderFloat("SSS Intensity", &a_intensity, kHumanSkinControlMin, kHumanSkinControlMax, "%.2f");
		Util::AddTooltip("Strength of skin softening. 0 keeps the original lighting; 1 uses the normal effect; higher values exaggerate it.");
		Util::Widgets::SliderFloat("SSS Saturation", &a_saturation, kHumanSkinControlMin, kHumanSkinControlMax, "%.2f");
		Util::AddTooltip("Color intensity of the finished skin lighting. Lower values make it more neutral; higher values make it more vivid.");
		Util::Widgets::SliderFloat("Skin Brightness", &a_brightness, kHumanSkinControlMin, kHumanSkinControlMax, "%.2f");
		Util::AddTooltip("Brightness of softened skin lighting. Higher values brighten it; its effect also depends on SSS Intensity.");
		Util::Widgets::SliderFloat("Skin Saturation", &a_baseSaturation, kHumanSkinControlMin, kHumanSkinControlMax, "%.2f");
		Util::AddTooltip("Color intensity of softened light before it mixes with the original skin lighting. Higher values make this contribution more vivid.");
		ImGui::PopID();
	}

	void ApplyClampedHumanSkinControls(
		float& a_dstIntensity,
		float& a_dstSaturation,
		float& a_dstBrightness,
		float& a_dstBaseSaturation,
		float a_srcIntensity,
		float a_srcSaturation,
		float a_srcBrightness,
		float a_srcBaseSaturation)
	{
		a_dstIntensity = ClampHumanSkinControl(a_srcIntensity);
		a_dstSaturation = ClampHumanSkinControl(a_srcSaturation);
		a_dstBrightness = ClampHumanSkinControl(a_srcBrightness);
		a_dstBaseSaturation = ClampHumanSkinControl(a_srcBaseSaturation);
	}

	void ApplyLegacyHumanControl(
		const json& a_json,
		const char* a_legacyKey,
		const char* a_maleKey,
		float& a_maleSetting,
		float& a_femaleSetting)
	{
		if (a_json.contains(a_legacyKey) && !a_json.contains(a_maleKey)) {
			const float value = a_json[a_legacyKey].get<float>();
			a_maleSetting = value;
			a_femaleSetting = value;
		}
	}
}

void SubsurfaceScattering::DrawSettings()
{
	MenuUI::SettingsPage page("SubsurfaceScattering", {
														  { "model", "Model", "Choose how light passes through skin.", "Separable or Burley scattering", true, true, "Choose model and profiles", nullptr, nullptr, true, true, nullptr, "profiles" },
														  { "profiles", "Profiles", "Refine the chosen model for ordinary and humanoid materials.", "Base and humanoid skin response", true, true, nullptr },
													  });

	if (page.Is("model")) {
		Util::UIntCheckbox("Enable Character Lighting", settings.EnableCharacterLighting);
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::Text("Adds the original game's extra light on characters. Off lets scene lighting alone determine their brightness, avoiding an artificial glow.");
		}
		{
			const auto characterLightingDisabled = Util::DisableGuard(!settings.EnableCharacterLighting);
			Util::Widgets::SliderFloat("Strength", &settings.CharacterLightingStrength, 0, 5, "%.2f");
			Util::AddTooltip("Brightness of the extra character light. 0 removes it; higher values brighten characters independently of nearby lights.");
		}
	}

	const auto scatteringDisabled = Util::DisableGuard(!settings.EnableSubsurfaceScattering);
	if (page.Is("model")) {
		static constexpr MenuUI::Choice models[]{
			{ "separable", "Separable SSS", "", "Softens skin lighting with a simple blur. Tune its spread and strength in Profiles." },
			{ "burley", "Burley", "", "Spreads light under the skin using a different model. Tune its quality and skin color in Profiles; higher quality costs more rendering work." }
		};
		MenuUI::ChoiceSetting("Scattering model", &settings.SSMode, models);
	}

	if (page.Is("profiles") && settings.SSMode == 0) {
		MenuUI::DetailGrid profileGrid("SeparableProfiles", 2, ImGui::GetFontSize() * 32);
		const Util::Widgets::ControlLayout controls(true);
		{
			profileGrid.Next();
			MenuUI::SectionPanelScope sectionPanels;
			MenuUI::SectionHeading("Base Profile");
			ImGui::PushID("Base Profile");
			Util::Widgets::SliderFloat("Blur Radius", &settings.BaseProfile.BlurRadius, 0, 3, "%.2f");
			if (auto _tt = Util::HoverTooltipWrapper()) {
				ImGui::Text("How widely light spreads through the skin. Higher values soften shadows and small surface detail.");
			}

			Util::Widgets::SliderFloat("Thickness", &settings.BaseProfile.Thickness, 0, 3, "%.2f");
			if (auto _tt = Util::HoverTooltipWrapper()) {
				ImGui::Text("How strongly depth changes limit skin softening. Higher values keep the blur from crossing edges; lower values let it spread farther.");
			}

			updateKernels |= Util::Widgets::ColorEdit3("Strength", (float*)&settings.BaseProfile.Strength);
			Util::AddTooltip("How much each color is softened. Higher values spread more of that color; 0 leaves it unchanged.");
			updateKernels |= Util::Widgets::ColorEdit3("Falloff", (float*)&settings.BaseProfile.Falloff);
			Util::AddTooltip("How far red, green and blue light spread through the skin. Higher values spread the selected color farther.");

			ImGui::PopID();
		}

		{
			profileGrid.Next();
			MenuUI::SectionPanelScope sectionPanels;
			MenuUI::SectionHeading("Humanoid Profile");
			ImGui::PushID("Humanoid Profile");
			Util::Widgets::SliderFloat("Blur Radius", &settings.HumanProfile.BlurRadius, 0, 3, "%.2f");
			if (auto _tt = Util::HoverTooltipWrapper()) {
				ImGui::Text("How widely light spreads through the skin. Higher values soften shadows and small surface detail.");
			}

			Util::Widgets::SliderFloat("Thickness", &settings.HumanProfile.Thickness, 0, 3, "%.2f");
			if (auto _tt = Util::HoverTooltipWrapper()) {
				ImGui::Text("How strongly depth changes limit skin softening. Higher values keep the blur from crossing edges; lower values let it spread farther.");
			}

			updateKernels |= Util::Widgets::ColorEdit3("Strength", (float*)&settings.HumanProfile.Strength);
			Util::AddTooltip("How much each color is softened. Higher values spread more of that color; 0 leaves it unchanged.");
			updateKernels |= Util::Widgets::ColorEdit3("Falloff", (float*)&settings.HumanProfile.Falloff);
			Util::AddTooltip("How far red, green and blue light spread through the skin. Higher values spread the selected color farther.");

			ImGui::PopID();
		}
	} else if (page.Is("profiles") && settings.SSMode == 1) {
		int burleySamples = static_cast<int>(settings.BurleySamples);
		if (Util::Widgets::SliderInt("Burley Samples", &burleySamples, 1, 64, "%d", ImGuiSliderFlags_AlwaysClamp))
			settings.BurleySamples = static_cast<uint>(std::clamp(burleySamples, 1, 64));
		Util::AddTooltip("Quality of skin softening. Higher values reduce grain and give smoother results, at a higher rendering cost.");
		MenuUI::DetailGrid profileGrid("BurleyProfiles", 2, ImGui::GetFontSize() * 32);
		const Util::Widgets::ControlLayout controls(true);
		{
			profileGrid.Next();
			MenuUI::SectionPanelScope sectionPanels;
			MenuUI::SectionHeading("Base Profile");
			ImGui::PushID("Base Profile");
			Util::Widgets::ColorEdit3("Mean Free Path Color", (float*)&settings.MeanFreePathBase);
			if (auto _tt = Util::HoverTooltipWrapper()) {
				ImGui::Text("Light penetration in red, green and blue, scaled by Mean Free Path Distance.");
			}
			Util::Widgets::SliderFloat("Mean Free Path Distance", &settings.MeanFreePathBase.w, 0.01f, 10.0f, "%.2f");
			if (auto _tt = Util::HoverTooltipWrapper()) {
				ImGui::Text("How far light travels under the skin. Higher values give a softer, more translucent appearance.");
			}
			ImGui::PopID();
		}

		{
			profileGrid.Next();
			MenuUI::SectionPanelScope sectionPanels;
			MenuUI::SectionHeading("Humanoid Profile");
			ImGui::PushID("Humanoid Profile");
			Util::Widgets::ColorEdit3("Mean Free Path Color", (float*)&settings.MeanFreePathHuman);
			if (auto _tt = Util::HoverTooltipWrapper()) {
				ImGui::Text("Light penetration in red, green and blue, scaled by Mean Free Path Distance.");
			}
			Util::Widgets::SliderFloat("Mean Free Path Distance", &settings.MeanFreePathHuman.w, 0.01f, 10.0f, "%.2f");
			if (auto _tt = Util::HoverTooltipWrapper()) {
				ImGui::Text("How far light travels under the skin. Higher values give a softer, more translucent appearance.");
			}

			profileGrid.Next();
			DrawHumanSkinControls("Humanoid Skin (Male)", settings.HumanMaleSSSIntensity, settings.HumanMaleSSSSaturation, settings.HumanMaleSSSBrightness, settings.HumanMaleSSSBaseSaturation);
			profileGrid.Next();
			DrawHumanSkinControls("Humanoid Skin (Female)", settings.HumanFemaleSSSIntensity, settings.HumanFemaleSSSSaturation, settings.HumanFemaleSSSBrightness, settings.HumanFemaleSSSBaseSaturation);

			ImGui::PopID();
		}
	}

	ImGui::Spacing();
	ImGui::Spacing();
}

void SubsurfaceScattering::DrawPerformanceSettings(bool)
{
	Util::Widgets::Checkbox("Enabled", &settings.EnableSubsurfaceScattering);
	const auto scatteringDisabled = Util::DisableGuard(!settings.EnableSubsurfaceScattering);

	ImGui::TextUnformatted("SSS Mode");
	Util::Widgets::RadioButton("Separable SSS", &settings.SSMode, 0);
	ImGui::SameLine();
	Util::Widgets::RadioButton("Burley", &settings.SSMode, 1);

	if (settings.SSMode == 1) {
		int burleySamples = static_cast<int>(settings.BurleySamples);
		if (Util::Widgets::SliderInt("Burley Samples", &burleySamples, 1, 64, "%d", ImGuiSliderFlags_AlwaysClamp))
			settings.BurleySamples = static_cast<uint>(std::clamp(burleySamples, 1, 64));
	}
}

json SubsurfaceScattering::CapturePerformanceSettingsState() const
{
	return settings;
}

void SubsurfaceScattering::SetPerformanceCostMeasurementEnabled(bool a_enabled)
{
	if (a_enabled) {
		settings = Settings{};
		updateKernels = true;
		return;
	}

	settings.EnableSubsurfaceScattering = false;
}

json SubsurfaceScattering::CapturePerformanceCostMeasurementState() const
{
	return settings;
}

void SubsurfaceScattering::RestorePerformanceCostMeasurementState(const json& a_state)
{
	if (!a_state.is_object())
		return;

	settings = ReadSettingsWithDefaults(a_state);
	updateKernels = true;
}

float3 SubsurfaceScattering::Gaussian(DiffusionProfile& a_profile, float variance, float r)
{
	/**
     * We use a falloff to modulate the shape of the profile. Big falloffs
     * spreads the shape making it wider, while small falloffs make it
     * narrower.
     */
	float falloff[3] = { a_profile.Falloff.x, a_profile.Falloff.y, a_profile.Falloff.z };
	float g[3];
	for (int i = 0; i < 3; i++) {
		float rr = r / (0.001f + falloff[i]);
		g[i] = exp((-(rr * rr)) / (2.0f * variance)) / (2.0f * 3.14f * variance);
	}
	return float3(g[0], g[1], g[2]);
}

float3 SubsurfaceScattering::Profile(DiffusionProfile& a_profile, float r)
{
	/**
     * We used the red channel of the original skin profile defined in
     * [d'Eon07] for all three channels. We noticed it can be used for green
     * and blue channels (scaled using the falloff parameter) without
     * introducing noticeable differences and allowing for total control over
     * the profile. For example, it allows to create blue SSS gradients, which
     * could be useful in case of rendering blue creatures.
     */
	return  // 0.233f * gaussian(0.0064f, r) + /* We consider this one to be directly bounced light, accounted by the strength parameter (see @STRENGTH) */
		0.100f * Gaussian(a_profile, 0.0484f, r) +
		0.118f * Gaussian(a_profile, 0.187f, r) +
		0.113f * Gaussian(a_profile, 0.567f, r) +
		0.358f * Gaussian(a_profile, 1.99f, r) +
		0.078f * Gaussian(a_profile, 7.41f, r);
}

void SubsurfaceScattering::CalculateKernel(DiffusionProfile& a_profile, Kernel& kernel)
{
	uint nSamples = SSSS_N_SAMPLES;

	const float RANGE = nSamples > 20 ? 3.0f : 2.0f;
	const float EXPONENT = 2.0f;

	// Calculate the offsets:
	float step = 2.0f * RANGE / (nSamples - 1);
	for (uint i = 0; i < nSamples; i++) {
		float o = -RANGE + float(i) * step;
		float sign = o < 0.0f ? -1.0f : 1.0f;
		kernel.Sample[i].w = RANGE * sign * abs(pow(o, EXPONENT)) / pow(RANGE, EXPONENT);
	}

	// Calculate the weights:
	for (uint i = 0; i < nSamples; i++) {
		float w0 = i > 0 ? abs(kernel.Sample[i].w - kernel.Sample[i - 1].w) : 0.0f;
		float w1 = i < nSamples - 1 ? abs(kernel.Sample[i].w - kernel.Sample[i + 1].w) : 0.0f;
		float area = (w0 + w1) / 2.0f;
		float3 t = area * Profile(a_profile, kernel.Sample[i].w);
		kernel.Sample[i].x = t.x;
		kernel.Sample[i].y = t.y;
		kernel.Sample[i].z = t.z;
	}

	// We want the offset 0.0 to come first:
	float4 t = kernel.Sample[nSamples / 2];
	for (uint i = nSamples / 2; i > 0; i--)
		kernel.Sample[i] = kernel.Sample[i - 1];
	kernel.Sample[0] = t;

	// Calculate the sum of the weights, we will need to normalize them below:
	float3 sum = float3(0.0f, 0.0f, 0.0f);
	for (uint i = 0; i < nSamples; i++)
		sum += float3(kernel.Sample[i]);

	// Normalize the weights:
	for (uint i = 0; i < nSamples; i++) {
		kernel.Sample[i].x /= sum.x;
		kernel.Sample[i].y /= sum.y;
		kernel.Sample[i].z /= sum.z;
	}

	// Tweak them using the desired strength. The first one is:
	//     lerp(1.0, kernel[0].rgb, strength)
	kernel.Sample[0].x = (1.0f - a_profile.Strength.x) * 1.0f + a_profile.Strength.x * kernel.Sample[0].x;
	kernel.Sample[0].y = (1.0f - a_profile.Strength.y) * 1.0f + a_profile.Strength.y * kernel.Sample[0].y;
	kernel.Sample[0].z = (1.0f - a_profile.Strength.z) * 1.0f + a_profile.Strength.z * kernel.Sample[0].z;

	// The others:
	//     lerp(0.0, kernel[0].rgb, strength)
	for (uint i = 1; i < nSamples; i++) {
		kernel.Sample[i].x *= a_profile.Strength.x;
		kernel.Sample[i].y *= a_profile.Strength.y;
		kernel.Sample[i].z *= a_profile.Strength.z;
	}
}

void SubsurfaceScattering::SkinBounds::Add(RE::BSGeometry* a_geometry)
{
	if (fullScreen)
		return;
	if (!a_geometry || count == spheres.size() || a_geometry->GetFlags().any(RE::NiAVObject::Flag::kFixedBound)) {
		fullScreen = true;
		return;
	}
	const auto& bound = a_geometry->worldBound;
	if (!(bound.radius > 0) || !std::isfinite(bound.radius) ||
		!std::isfinite(bound.center.x) || !std::isfinite(bound.center.y) || !std::isfinite(bound.center.z)) {
		fullScreen = true;
		return;
	}
	spheres[count++] = bound;
}

SSS::DispatchPlan SubsurfaceScattering::GetDispatchPlan() const
{
	const auto width = blurCBData.ActiveDim[0], height = blurCBData.ActiveDim[1];
	const SSS::Regions fullRegions{ SSS::Rect{ 0, 0, width, height }, SSS::Rect{} };
	const SSS::DispatchPlan full{ fullRegions, fullRegions };
	if (skinBounds.fullScreen || !globals::state || !globals::state->inWorld)
		return full;

	// The vertical pass needs horizontal results beyond the skin mask. The
	// near plane bounds every valid scene depth without trusting mesh depth.
	double verticalPadding = 1;
	if (settings.SSMode == 0) {
		const double nearDepth = globals::game::cameraNear ? *globals::game::cameraNear : 0;
		const double projection = 1.0 / std::tan(blurCBData.SSSS_FOVY * (3.141592653589793 / 360.0));
		if (!std::isfinite(blurCBData.BaseProfile.x) || !std::isfinite(blurCBData.HumanProfile.x))
			return full;
		const double radius = std::max(std::abs(blurCBData.BaseProfile.x), std::abs(blurCBData.HumanProfile.x));
		if (!(nearDepth > 0) || !std::isfinite(nearDepth) || !std::isfinite(projection) || !std::isfinite(radius))
			return full;
		double kernelReach = 0;
		for (const auto* kernel : { &blurCBData.BaseKernel, &blurCBData.HumanKernel }) {
			for (const auto& sample : kernel->Sample) {
				if (!std::isfinite(sample.w))
					return full;
				kernelReach = std::max(kernelReach, static_cast<double>(std::abs(sample.w)));
			}
		}
		verticalPadding += std::ceil(kernelReach * radius * std::abs(projection) * height / (3.0 * nearDepth) * 1.001) + 1;
		if (!std::isfinite(verticalPadding))
			return full;
	}

	SSS::DispatchPlan plan{};
	const uint32_t eyeCount = globals::game::isVR ? 2 : 1;
	for (uint32_t eye = 0; eye < eyeCount; ++eye) {
		const uint32_t offset = eye ? width / 2 : 0;
		const uint32_t eyeWidth = eyeCount == 1 ? width : eye ? width - offset :
		                                                        width / 2;
		const auto& frame = globals::game::frameBufferCached;
		const auto& origin = frame.GetCameraPosAdjust(eye);
		const auto viewProjection = frame.GetCameraViewProjUnjittered(eye).Transpose();
		const auto rasterProjection = frame.GetCameraViewProj(eye).Transpose();
		NeuralRendering::CharacterRect combined{};
		for (uint32_t i = 0; i < skinBounds.count; ++i) {
			const auto& sphere = skinBounds.spheres[i];
			const auto box = Util::GeometryBounds::FromCenterExtent(
				{ sphere.center.x, sphere.center.y, sphere.center.z }, { sphere.radius, sphere.radius, sphere.radius });
			if (!box.IsValid())
				return full;
			std::array<NeuralRendering::CharacterClipPoint, 8> corners{}, rasterCorners{};
			for (uint32_t corner = 0; corner < 8; ++corner) {
				const float4 point{
					(corner & 1 ? box.maximum[0] : box.minimum[0]) - origin.x,
					(corner & 2 ? box.maximum[1] : box.minimum[1]) - origin.y,
					(corner & 4 ? box.maximum[2] : box.minimum[2]) - origin.z, 1
				};
				const auto clip = DirectX::SimpleMath::Vector4::Transform(point, viewProjection);
				const auto raster = DirectX::SimpleMath::Vector4::Transform(point, rasterProjection);
				// Eye-plane intersections and invalid transforms cannot exclude pixels.
				if (!(clip.w > 0) || !(raster.w > 0))
					return full;
				corners[corner] = { clip.x, clip.y, clip.w };
				rasterCorners[corner] = { raster.x, raster.y, raster.w };
			}
			NeuralRendering::CharacterRect projected{};
			const auto result = NeuralRendering::ResolveCharacterProjectionPair(corners, rasterCorners, eyeWidth, height, projected);
			if (result == NeuralRendering::CharacterProjectionResult::Uncertain)
				return full;
			combined = NeuralRendering::CharacterRegionPolicy::Union(combined, projected);
			if (combined.minX == 0 && combined.minY == 0 && combined.maxX == eyeWidth && combined.maxY == height)
				break;
		}
		if (combined.IsValid()) {
			const auto pad = static_cast<uint32_t>(std::min(verticalPadding, static_cast<double>(height)));
			plan.producers[eye] = {
				offset + (combined.minX > 0 ? combined.minX - 1 : 0),
				combined.minY > pad ? combined.minY - pad : 0,
				offset + std::min(combined.maxX + 1, eyeWidth),
				std::min(combined.maxY + pad, height)
			};
			plan.receivers[eye] = {
				plan.producers[eye].left,
				combined.minY > 0 ? combined.minY - 1 : 0,
				plan.producers[eye].right,
				std::min(combined.maxY + 1, height)
			};
		}
	}
	return plan;
}

SSS::DeferredInput SubsurfaceScattering::DrawSSS(const RE::BSGraphics::RenderTargetData& a_main, bool a_deferCopy)
{
	if (!settings.EnableSubsurfaceScattering) {
		skinBounds.Clear();
		return {};
	}

	if (skinBounds.Empty())
		return {};

	if (settings.SSMode == 0) {
		if (!GetComputeShaderHorizontalBlur() || !GetComputeShaderVerticalBlur())
			return {};
	} else if (settings.SSMode == 1 && !GetComputeShaderBurley()) {
		return {};
	}

	ZoneScoped;
	CS_GPU_PASS("SubsurfaceScattering::DrawSSS");

	const bool submitStageSceneDomain = globals::features::upscaling.loaded && globals::features::upscaling.IsSubmitStageUpscalingActive();
	const auto sssSize = submitStageSceneDomain ? Util::ConvertToDynamic(globals::state->screenSize, true) : globals::state->screenSize;
	const auto sssWidth = static_cast<uint32_t>(std::max(1l, std::lround(sssSize.x)));
	const auto sssHeight = static_cast<uint32_t>(std::max(1l, std::lround(sssSize.y)));

	auto renderer = globals::game::renderer;
	auto context = globals::d3d::context;
	if (!renderer || !context || !blurCB)
		return {};

	if (!EnsureBlurHorizontalTemp(a_main, sssWidth, sssHeight, false))
		return {};

	const auto& main = a_main;
	if (!main.texture || !main.SRV || !main.UAV)
		return {};

	auto mask = renderer->GetRuntimeData().renderTargets[MASKS];
	auto albedo = renderer->GetRuntimeData().renderTargets[ALBEDO];
	auto normal = renderer->GetRuntimeData().renderTargets[NORMALROUGHNESS];
	if (!mask.SRV || !albedo.SRV || !normal.SRV)
		return {};

	if (!blurHorizontalTemp)
		return {};

	ID3D11UnorderedAccessView* blurUAV = blurHorizontalTemp->uav.get();
	if (!blurUAV || !blurHorizontalTemp->srv || !blurHorizontalTemp->resource)
		return {};

	{
		auto cameraData = Util::GetCameraData(0);

		blurCBData.SSSS_FOVY = atan(1.0f / cameraData.projMat.m[0][0]) * 2.0f * (180.0f / 3.14159265359f);

		blurCBData.BaseProfile = { settings.BaseProfile.BlurRadius, settings.BaseProfile.Thickness, 0, 0 };
		blurCBData.HumanProfile = { settings.HumanProfile.BlurRadius, settings.HumanProfile.Thickness, 0, 0 };

		blurCBData.BurleySamples = settings.BurleySamples;
		const auto activeSize = Util::ConvertToDynamic(globals::state->screenSize, true);
		blurCBData.BufferDim[0] = blurHorizontalTemp->desc.Width;
		blurCBData.BufferDim[1] = blurHorizontalTemp->desc.Height;
		// Clamp the active viewport to the allocation before packing either eye.
		blurCBData.ActiveDim[0] = static_cast<uint32_t>(std::lround(Util::ClampFinite(activeSize.x, 1.0f, static_cast<float>(blurCBData.BufferDim[0]), 1.0f)));
		blurCBData.ActiveDim[1] = static_cast<uint32_t>(std::lround(Util::ClampFinite(activeSize.y, 1.0f, static_cast<float>(blurCBData.BufferDim[1]), 1.0f)));
		if (globals::game::isVR && blurCBData.ActiveDim[0] < 2)
			return {};

		blurCBData.MeanFreePathBase = settings.MeanFreePathBase;
		blurCBData.MeanFreePathHuman = settings.MeanFreePathHuman;
	}

	const auto regionPlan = GetDispatchPlan();
	blurCBData.DispatchRects = regionPlan.producers;
	skinBounds.Clear();
	SSS::Dispatch dispatchCount(blurCBData.DispatchRects);
	const SSS::Regions full{ SSS::Rect{ 0, 0, blurCBData.ActiveDim[0], blurCBData.ActiveDim[1] }, SSS::Rect{} };
	const SSS::Dispatch fullDispatch(full);
	if (dispatchCount.x * dispatchCount.y >= fullDispatch.x * fullDispatch.y) {
		blurCBData.DispatchRects = full;
		dispatchCount = fullDispatch;
	}
	if (!dispatchCount.x || !dispatchCount.y)
		return {};

	auto receiverRows = blurCBData.DispatchRects;
	uint32_t receiverGroupsY = dispatchCount.y;
	if (settings.SSMode == 0) {
		receiverRows = SSS::SelectReceiverRows(blurCBData.DispatchRects, regionPlan.receivers);
		receiverGroupsY = SSS::Dispatch(receiverRows).y;
	}
	if (!receiverGroupsY)
		return {};
	blurCBData.ReceiverY0[0] = receiverRows[0].top;
	blurCBData.ReceiverY0[1] = receiverRows[0].bottom;
	blurCBData.ReceiverY1[0] = receiverRows[1].top;
	blurCBData.ReceiverY1[1] = receiverRows[1].bottom;
	blurCBData.DispatchSplit = dispatchCount.split;
	blurCB->Update(blurCBData);

	Util::BindGlobalConstantBuffersForCS(context);

	{
		ID3D11Buffer* buffer[1] = { blurCB->CB() };
		context->CSSetConstantBuffers(1, 1, buffer);

		ID3D11UnorderedAccessView* uav = blurUAV;
		context->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);

		ID3D11ShaderResourceView* views[5];
		views[0] = REX::W32::AsReal(main.SRV);
		views[1] = Util::GetCurrentSceneDepthSRV(true);
		views[2] = REX::W32::AsReal(mask.SRV);
		views[3] = REX::W32::AsReal(albedo.SRV);
		views[4] = REX::W32::AsReal(normal.SRV);

		context->CSSetShaderResources(0, ARRAYSIZE(views), views);

		if (settings.SSMode == 0) {
			// Horizontal pass to temporary texture
			{
				auto shader = GetComputeShaderHorizontalBlur();
				context->CSSetShader(shader, nullptr, 0);

				{
					CS_GPU_PASS("SubsurfaceScattering::HorizontalBlur");
					context->Dispatch(dispatchCount.x, dispatchCount.y, 1);
				}
			}

			uav = nullptr;
			context->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);

			// Vertical pass to main texture
			{
				views[0] = blurHorizontalTemp->srv.get();
				context->CSSetShaderResources(0, 1, views);

				ID3D11UnorderedAccessView* uavs[1] = { REX::W32::AsReal(main.UAV) };
				context->CSSetUnorderedAccessViews(0, 1, uavs, nullptr);

				auto shader = GetComputeShaderVerticalBlur();
				context->CSSetShader(shader, nullptr, 0);

				{
					CS_GPU_PASS("SubsurfaceScattering::VerticalBlur");
					context->Dispatch(dispatchCount.x, receiverGroupsY, 1);
				}
			}
		} else if (settings.SSMode == 1) {
			// Every pixel inside the produced regions is valid diffuse input.
			{
				auto shader = GetComputeShaderBurley();
				context->CSSetShader(shader, nullptr, 0);

				{
					CS_GPU_PASS("SubsurfaceScattering::Burley");
					context->Dispatch(dispatchCount.x, dispatchCount.y, 1);
				}

				uav = nullptr;
				context->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
			}
		}
	}

	ID3D11Buffer* buffer = nullptr;
	context->CSSetConstantBuffers(1, 1, &buffer);

	ID3D11ShaderResourceView* views[5]{ nullptr, nullptr, nullptr, nullptr, nullptr };
	context->CSSetShaderResources(0, ARRAYSIZE(views), views);

	ID3D11UnorderedAccessView* uavs[1]{ nullptr };
	context->CSSetUnorderedAccessViews(0, 1, uavs, nullptr);

	ID3D11ComputeShader* shader = nullptr;
	context->CSSetShader(shader, nullptr, 0);

	if (settings.SSMode != 1)
		return {};

	SSS::DeferredInput result(context, blurHorizontalTemp->resource.get(), blurHorizontalTemp->srv.get(), blurUAV,
		REX::W32::AsReal(main.texture), blurCBData.DispatchRects);
	if (!a_deferCopy)
		result.Materialize();
	return result;
}

bool SubsurfaceScattering::EnsureBlurHorizontalTemp(const RE::BSGraphics::RenderTargetData& main, uint32_t a_width, uint32_t a_height, bool a_throwOnFailure)
{
	const auto failPrerequisite = [a_throwOnFailure](const char* a_message) {
		if (a_throwOnFailure)
			throw std::runtime_error(a_message);
		return false;
	};

	if (!main.texture || !main.SRV || !main.UAV)
		return failPrerequisite("SubsurfaceScattering::EnsureBlurHorizontalTemp missing main render target resources");

	D3D11_TEXTURE2D_DESC texDesc{};
	REX::W32::AsReal(main.texture)->GetDesc(&texDesc);
	if (texDesc.Width == 0 || texDesc.Height == 0 || texDesc.SampleDesc.Count != 1 || texDesc.ArraySize != 1 || texDesc.MipLevels != 1 ||
		a_width > texDesc.Width || a_height > texDesc.Height)
		return failPrerequisite("SubsurfaceScattering::EnsureBlurHorizontalTemp invalid main render target size");

	a_width = std::clamp(a_width, 1u, texDesc.Width);
	a_height = std::clamp(a_height, 1u, texDesc.Height);

	if (blurHorizontalTemp &&
		blurHorizontalTemp->desc.Width == a_width &&
		blurHorizontalTemp->desc.Height == a_height &&
		blurHorizontalTemp->desc.Format == texDesc.Format &&
		blurHorizontalTemp->desc.MipLevels == texDesc.MipLevels &&
		blurHorizontalTemp->desc.ArraySize == texDesc.ArraySize &&
		blurHorizontalTemp->desc.SampleDesc.Count == texDesc.SampleDesc.Count &&
		blurHorizontalTemp->desc.SampleDesc.Quality == texDesc.SampleDesc.Quality &&
		blurHorizontalTemp->resource &&
		blurHorizontalTemp->srv &&
		blurHorizontalTemp->uav)
		return true;

	static uint32_t nextNonThrowingAllocationRetryFrame = 0;
	static uint32_t lastFailedWidth = 0;
	static uint32_t lastFailedHeight = 0;
	static bool loggedAllocationFailure = false;
	const auto handleAllocationFailure = [&]() {
		if (const auto state = globals::state)
			nextNonThrowingAllocationRetryFrame = state->frameCount + kBlurHorizontalTempAllocationRetryFrames;
		lastFailedWidth = a_width;
		lastFailedHeight = a_height;
		return false;
	};
	if (!a_throwOnFailure) {
		const auto state = globals::state;
		if (state &&
			state->frameCount < nextNonThrowingAllocationRetryFrame &&
			lastFailedWidth == a_width &&
			lastFailedHeight == a_height)
			return false;
	}

	texDesc.Width = a_width;
	texDesc.Height = a_height;
	texDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;

	D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc = {};
	REX::W32::AsReal(main.SRV)->GetDesc(&srvDesc);

	D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc = {};
	REX::W32::AsReal(main.UAV)->GetDesc(&uavDesc);

	try {
		auto replacement = std::make_unique<Texture2D>(texDesc, "SubsurfaceScattering::BlurHorizontalTemp");
		replacement->CreateSRV(srvDesc);
		replacement->CreateUAV(uavDesc);

		delete blurHorizontalTemp;
		blurHorizontalTemp = replacement.release();
		nextNonThrowingAllocationRetryFrame = 0;
		lastFailedWidth = 0;
		lastFailedHeight = 0;
		loggedAllocationFailure = false;
		return true;
	} catch (const std::exception& e) {
		if (a_throwOnFailure)
			throw;
		if (!loggedAllocationFailure) {
			logger::warn("[SSS] Skipping subsurface scattering because the blur temporary texture could not be allocated: {}", e.what());
			loggedAllocationFailure = true;
		}
		return handleAllocationFailure();
	} catch (...) {
		if (a_throwOnFailure)
			throw;
		if (!loggedAllocationFailure) {
			logger::warn("[SSS] Skipping subsurface scattering because the blur temporary texture could not be allocated.");
			loggedAllocationFailure = true;
		}
		return handleAllocationFailure();
	}
}

void SubsurfaceScattering::SetupResources()
{
	auto device = globals::d3d::device;
	static ID3D11Device* shaderDevice = nullptr;
	if (shaderDevice != device) {
		ClearShaderCache();
		delete blurHorizontalTemp;
		blurHorizontalTemp = nullptr;
		shaderDevice = device;
	}

	{
		delete blurCB;
		blurCB = new ConstantBuffer(ConstantBufferDesc<BlurCB>(), "SubsurfaceScattering::BlurCB");
	}

	auto renderer = globals::game::renderer;
	if (!renderer)
		return;

	static bool loggedMissingMainTarget = false;
	auto main = renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kMAIN];
	if (!main.texture || !main.SRV || !main.UAV) {
		delete blurHorizontalTemp;
		blurHorizontalTemp = nullptr;
		if (!loggedMissingMainTarget) {
			logger::warn("[SSS] Skipping setup because kMAIN is unavailable after render-target recreation.");
			loggedMissingMainTarget = true;
		}
		return;
	}
	loggedMissingMainTarget = false;

	D3D11_TEXTURE2D_DESC texDesc{};
	REX::W32::AsReal(main.texture)->GetDesc(&texDesc);

	EnsureBlurHorizontalTemp(main, texDesc.Width, texDesc.Height, false);
}

void SubsurfaceScattering::SetupRenderTargetResources()
{
	SetupResources();
}

void SubsurfaceScattering::Reset()
{
	skinBounds.Clear();
	if (auto state = globals::state) {
		ApplyClampedHumanSkinControls(
			state->sssHumanMaleIntensity,
			state->sssHumanMaleSaturation,
			state->sssHumanMaleBrightness,
			state->sssHumanMaleBaseSaturation,
			settings.HumanMaleSSSIntensity,
			settings.HumanMaleSSSSaturation,
			settings.HumanMaleSSSBrightness,
			settings.HumanMaleSSSBaseSaturation);
		ApplyClampedHumanSkinControls(
			state->sssHumanFemaleIntensity,
			state->sssHumanFemaleSaturation,
			state->sssHumanFemaleBrightness,
			state->sssHumanFemaleBaseSaturation,
			settings.HumanFemaleSSSIntensity,
			settings.HumanFemaleSSSSaturation,
			settings.HumanFemaleSSSBrightness,
			settings.HumanFemaleSSSBaseSaturation);
	}

	auto shaderManager = globals::game::smState;
	auto shaderCache = globals::shaderCache;
	shaderManager->characterLightEnabled = shaderCache->IsEnabled() ? settings.EnableCharacterLighting : true;
	if (shaderManager->characterLightEnabled) {
		if (CharacterLightingStrengthOriginal == -1.0f) {
			CharacterLightingStrengthOriginal = shaderManager->characterLightParams[2];
		}
		shaderManager->characterLightParams[2] = settings.CharacterLightingStrength * CharacterLightingStrengthOriginal;
	}

	if (updateKernels) {
		updateKernels = false;
		CalculateKernel(settings.BaseProfile, blurCBData.BaseKernel);
		CalculateKernel(settings.HumanProfile, blurCBData.HumanKernel);
	}
}

void SubsurfaceScattering::RestoreDefaultSettings()
{
	settings = {};
	updateKernels = true;
}

void SubsurfaceScattering::LoadSettings(json& o_json)
{
	settings = ReadSettingsWithDefaults(o_json);
	updateKernels = true;

	// Backward compatibility: older configs used one Human* control set.
	ApplyLegacyHumanControl(o_json, "HumanSSSIntensity", "HumanMaleSSSIntensity", settings.HumanMaleSSSIntensity, settings.HumanFemaleSSSIntensity);
	ApplyLegacyHumanControl(o_json, "HumanSSSSaturation", "HumanMaleSSSSaturation", settings.HumanMaleSSSSaturation, settings.HumanFemaleSSSSaturation);
	ApplyLegacyHumanControl(o_json, "HumanSSSBrightness", "HumanMaleSSSBrightness", settings.HumanMaleSSSBrightness, settings.HumanFemaleSSSBrightness);
	ApplyLegacyHumanControl(o_json, "HumanSSSBaseSaturation", "HumanMaleSSSBaseSaturation", settings.HumanMaleSSSBaseSaturation, settings.HumanFemaleSSSBaseSaturation);
}

void SubsurfaceScattering::SaveSettings(json& o_json)
{
	o_json = settings;
}

void SubsurfaceScattering::ClearShaderCache()
{
	horizontalSSBlur.Reset();
	verticalSSBlur.Reset();
	burleySS.Reset();
}

ID3D11ComputeShader* SubsurfaceScattering::GetComputeShaderHorizontalBlur()
{
	return horizontalSSBlur.Get(
		L"Data\\Shaders\\SubsurfaceScattering\\SeparableSSSCS.hlsl",
		{ { "HORIZONTAL", "" } },
		"cs_5_0",
		"main",
		"SubsurfaceScattering::HorizontalBlurCS");
}

ID3D11ComputeShader* SubsurfaceScattering::GetComputeShaderVerticalBlur()
{
	return verticalSSBlur.Get(
		L"Data\\Shaders\\SubsurfaceScattering\\SeparableSSSCS.hlsl",
		{},
		"cs_5_0",
		"main",
		"SubsurfaceScattering::VerticalBlurCS");
}

ID3D11ComputeShader* SubsurfaceScattering::GetComputeShaderBurley()
{
	return burleySS.Get(
		L"Data\\Shaders\\SubsurfaceScattering\\SeparableSSSCS.hlsl",
		{ { "BURLEY", "" } },
		"cs_5_0",
		"main",
		"SubsurfaceScattering::BurleyCS");
}

void SubsurfaceScattering::DataLoaded()
{
	isBeastRaceKeyword = RE::TESForm::LookupByEditorID<RE::BGSKeyword>("IsBeastRace");
	if (!isBeastRaceKeyword)
		logger::warn("[Subsurface Scattering] IsBeastRace keyword was not found; using conservative race classification");
}

void SubsurfaceScattering::PostPostLoad()
{
	Hooks::Install();
}

void SubsurfaceScattering::BSLightingShader_SetupSkin(RE::BSRenderPass* a_pass)
{
	auto deferred = globals::deferred;
	auto state = globals::state;

	if (deferred->deferredPass) {
		if (settings.EnableSubsurfaceScattering && a_pass) {
			using Technique = SIE::ShaderCache::LightingShaderTechniques;
			const auto technique = SIE::ShaderCache::GetLightingPassTechnique(a_pass->passEnum);
			if (technique == Technique::Facegen || technique == Technique::FacegenRGBTint || technique == Technique::Hair)
				skinBounds.Add(a_pass->geometry);
		}
		bool isBeastRace = true;
		bool isFemale = false;

		if (a_pass && a_pass->shaderProperty &&
			a_pass->shaderProperty->flags.any(RE::BSShaderProperty::EShaderPropertyFlag::kFace, RE::BSShaderProperty::EShaderPropertyFlag::kFaceGenRGBTint,
				RE::BSShaderProperty::EShaderPropertyFlag::kHairTint)) {
			auto geometry = a_pass->geometry;
			if (geometry) {
				if (auto userData = geometry->GetUserData()) {
					if (auto actor = userData->As<RE::Actor>()) {
						if (auto race = actor->GetRace(); race && isBeastRaceKeyword)
							isBeastRace = race->HasKeyword(isBeastRaceKeyword);
						if (auto base = actor->GetActorBase())
							isFemale = GetNPCIsFemale(base);
					}
				}
			}
		}

		state->permutationData.ExtraShaderDescriptor &= ~((uint)State::ExtraShaderDescriptors::IsBeastRace | (uint)State::ExtraShaderDescriptors::IsFemale);
		if (isBeastRace)
			state->permutationData.ExtraShaderDescriptor |= (uint)State::ExtraShaderDescriptors::IsBeastRace;
		if (isFemale)
			state->permutationData.ExtraShaderDescriptor |= (uint)State::ExtraShaderDescriptors::IsFemale;
	}
}

void SubsurfaceScattering::Hooks::BSLightingShader_SetupGeometry::thunk(RE::BSShader* This, RE::BSRenderPass* Pass, uint32_t RenderFlags)
{
	globals::features::subsurfaceScattering.BSLightingShader_SetupSkin(Pass);
	func(This, Pass, RenderFlags);
}
