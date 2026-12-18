#include "Skylighting.h"
#include "Diagnostics/SkylightingDetailRuntime.h"
#include "Menu/FeaturePresets.h"
#include "Menu/SettingsPage.h"
#include "Utils/UI.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <utility>

#include "Deferred.h"
#include "GpuPass.h"
#include "ShaderCache.h"
#include "State.h"
#include "Utils/D3D.h"
#include "Utils/RendererContextAccess.h"
#include "Utils/RuntimeToggle.h"

namespace
{
	constexpr uint kOcclusionCornerCount = 4;
	constexpr uint kAllOcclusionCornersMask = (1u << kOcclusionCornerCount) - 1u;
	constexpr float kOcclusionBelowGridMargin = 512.0f;

	std::unique_ptr<Texture2D> CreateOcclusionTexture(const D3D11_TEXTURE2D_DESC& a_textureDesc,
		const D3D11_SHADER_RESOURCE_VIEW_DESC& a_srvDesc, const D3D11_DEPTH_STENCIL_VIEW_DESC& a_dsvDesc, const char* a_name)
	{
		auto texture = std::make_unique<Texture2D>(a_textureDesc, a_name);
		texture->CreateSRV(a_srvDesc);
		texture->CreateDSV(a_dsvDesc);
		return texture;
	}

	struct ProbeGridPreset
	{
		uint Width;
		uint Height;
		uint Depth;
		const char* Label;
	};

	constexpr std::array<ProbeGridPreset, 3> kProbeGridPresets = {
		ProbeGridPreset{ 128, 128, 64, "Performance (128 x 128 x 64)" },
		ProbeGridPreset{ 192, 192, 96, "Balanced (192 x 192 x 96)" },
		ProbeGridPreset{ 256, 256, 128, "Quality (256 x 256 x 128)" },
	};
	static_assert([] {
		for (const auto& preset : kProbeGridPresets) {
			if (preset.Width != preset.Height || preset.Width != preset.Depth * 2)
				return false;
		}
		return true;
	}(),
		"Probe tangent weighting requires cubic world-space cells");
	constexpr uint kQualityProbeGrid = static_cast<uint>(kProbeGridPresets.size() - 1);
	static_assert(kQualityProbeGrid == 2);

	struct SkylightingPerformancePreset
	{
		const char* Name;
		const char* Description;
		uint ProbeGridQuality;
		uint OcclusionUpdateInterval;
		uint ProbeUpdateInterval;
		uint StableSliceCount;
		float ProbeFieldSizeCells;
		bool EnableReducedUpdateFrequency;
		bool EnableIncrementalProbeUpdates;
		bool IncludeMarkedRoofOccluders = true;
	};

	constexpr std::array<SkylightingPerformancePreset, 4> kSkylightingPerformancePresets = {
		SkylightingPerformancePreset{
			"Performance",
			"Lowest cost Skylighting preset while the feature remains enabled.",
			0,
			8,
			16,
			8,
			2.5f,
			true,
			true },
		SkylightingPerformancePreset{
			"Balanced",
			"Moderate probe resolution and update rate.",
			1,
			6,
			13,
			11,
			Skylighting::Settings::kBalancedProbeFieldSizeCells,
			true,
			true },
		SkylightingPerformancePreset{
			"Quality",
			"Higher probe resolution with more frequent updates.",
			kQualityProbeGrid,
			5,
			9,
			13,
			3.8333333f,
			true,
			true },
		SkylightingPerformancePreset{
			"Hoshipa",
			"Highest quality Skylighting preset from the Hoshipa configuration.",
			kQualityProbeGrid,
			3,
			6,
			16,
			4.5f,
			true,
			true },
	};

	uint ClampProbeGridQuality(uint a_quality)
	{
		// Persisted values above the supported range migrate to Quality.
		return std::min(a_quality, kQualityProbeGrid);
	}

	const ProbeGridPreset& GetProbeGridPreset(uint a_quality)
	{
		return kProbeGridPresets[ClampProbeGridQuality(a_quality)];
	}

	float4 EvaluateDirectionalSHBasis4Pi(const float3& a_direction)
	{
		// Keep in sync with SphericalHarmonics::Evaluate in package/Shaders/Common/Spherical Harmonics/SphericalHarmonics.hlsli.
		constexpr float shL0 = 0.28209479177387814347f;
		constexpr float shL1 = 0.48860251190291992159f;
		constexpr float fourPi = 12.56637061435917295385f;
		return {
			shL0 * fourPi,
			-shL1 * a_direction.y * fourPi,
			shL1 * a_direction.z * fourPi,
			-shL1 * a_direction.x * fourPi
		};
	}

	uint ClampStableSliceCount(uint a_sliceCount, uint a_maxSlices)
	{
		const uint maxSlices = std::max(1u, a_maxSlices);
		return std::clamp(a_sliceCount, 1u, maxSlices);
	}

	uint ClampUpdateInterval(uint a_interval)
	{
		return std::clamp(a_interval, 1u, 32u);
	}

	float ClampProbeFieldSize(float a_size)
	{
		constexpr float minSize = Skylighting::Settings::kWorldCellSize * Skylighting::Settings::kMinProbeFieldSizeCells;
		constexpr float maxSize = Skylighting::Settings::kWorldCellSize * Skylighting::Settings::kMaxProbeFieldSizeCells;

		if (!std::isfinite(a_size))
			return Skylighting::Settings::kDefaultProbeFieldSize;

		return std::clamp(a_size, minSize, maxSize);
	}

	uint GetOcclusionUpdateInterval(const Skylighting::Settings& a_settings)
	{
		return a_settings.EnableReducedUpdateFrequency ? ClampUpdateInterval(a_settings.OcclusionUpdateInterval) : 1u;
	}

	uint GetProbeUpdateInterval(const Skylighting::Settings& a_settings)
	{
		if (!a_settings.EnableReducedUpdateFrequency)
			return 1u;

		return std::max(ClampUpdateInterval(a_settings.ProbeUpdateInterval), ClampUpdateInterval(a_settings.OcclusionUpdateInterval));
	}

	uint ClampProbeUpdateIntervalAgainstOcclusion(const Skylighting::Settings& a_settings, uint a_probeInterval)
	{
		return std::max(ClampUpdateInterval(a_probeInterval), ClampUpdateInterval(a_settings.OcclusionUpdateInterval));
	}

	bool UsesIncrementalProbeSlices(const Skylighting::Settings& a_settings, uint a_probeDepth)
	{
		return a_settings.EnableIncrementalProbeUpdates &&
		       ClampStableSliceCount(a_settings.StableSliceCount, a_probeDepth) < a_probeDepth;
	}

	uint WrapIndex(int a_value, uint a_modulus)
	{
		const int modulus = std::max(1, static_cast<int>(a_modulus));
		int wrapped = a_value % modulus;
		if (wrapped < 0)
			wrapped += modulus;
		return static_cast<uint>(wrapped);
	}

	uint GetOcclusionCornerBit(uint a_corner)
	{
		return 1u << a_corner;
	}

	void ResetProbeUpdateWindow(Skylighting& a_skylighting)
	{
		a_skylighting.probeUpdateSliceCursor = 0;
		a_skylighting.probeUpdateCornerMask = 0;
	}

	void ApplyOcclusionCornerFrustum(uint a_corner, RE::NiFrustum& a_frustum)
	{
		const float frustumSize = a_frustum.fTop;

		a_frustum.fBottom = (a_corner == 0 || a_corner == 1) ? -frustumSize : 0.0f;
		a_frustum.fLeft = (a_corner == 0 || a_corner == 2) ? -frustumSize : 0.0f;
		a_frustum.fRight = (a_corner == 1 || a_corner == 3) ? frustumSize : 0.0f;
		a_frustum.fTop = (a_corner == 2 || a_corner == 3) ? frustumSize : 0.0f;
	}

	bool IsUpdateDue(uint32_t a_frame, const std::optional<uint32_t>& a_lastUpdateFrame, uint a_interval)
	{
		return !a_lastUpdateFrame || a_frame - *a_lastUpdateFrame >= a_interval;
	}

	void ApplyPlatformDefaults(Skylighting::Settings& a_settings)
	{
		a_settings = {};
	}

	void NormalizeSettingsForRuntime(Skylighting::Settings& a_settings)
	{
		constexpr float maxZenith = Skylighting::Settings{}.MaxZenith;
		a_settings.MaxZenith = std::isfinite(a_settings.MaxZenith) ? std::clamp(a_settings.MaxZenith, 0.0f, maxZenith) : maxZenith;
		a_settings.ProbeFieldSize = ClampProbeFieldSize(a_settings.ProbeFieldSize);
		a_settings.ProbeGridQuality = ClampProbeGridQuality(a_settings.ProbeGridQuality);
		a_settings.OcclusionUpdateInterval = ClampUpdateInterval(a_settings.OcclusionUpdateInterval);
		a_settings.ProbeUpdateInterval = ClampProbeUpdateIntervalAgainstOcclusion(a_settings, a_settings.ProbeUpdateInterval);
	}

	bool IsTexture2DArraySRV(ID3D11ShaderResourceView* a_srv, uint32_t a_requiredSlices)
	{
		if (!a_srv)
			return false;

		D3D11_SHADER_RESOURCE_VIEW_DESC viewDesc{};
		a_srv->GetDesc(&viewDesc);
		if (viewDesc.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2DARRAY ||
			viewDesc.Texture2DArray.ArraySize < a_requiredSlices) {
			return false;
		}

		winrt::com_ptr<ID3D11Resource> resource;
		a_srv->GetResource(resource.put());
		if (!resource)
			return false;

		winrt::com_ptr<ID3D11Texture2D> texture;
		if (FAILED(resource->QueryInterface(__uuidof(ID3D11Texture2D), texture.put_void())) || !texture)
			return false;

		D3D11_TEXTURE2D_DESC textureDesc{};
		texture->GetDesc(&textureDesc);
		return textureDesc.Width > 0 &&
		       textureDesc.Height > 0 &&
		       textureDesc.ArraySize >= a_requiredSlices &&
		       textureDesc.SampleDesc.Count == 1;
	}

	void ApplySkylightingRuntimeEnabledChange(Skylighting& a_skylighting, bool a_previousEnabled)
	{
		if (a_previousEnabled == a_skylighting.settings.EnableSkylighting)
			return;

		a_skylighting.QueueResetSkylighting();
	}

	void DrawSkylightingRuntimeToggle(Skylighting& a_skylighting)
	{
		const bool previousEnabled = a_skylighting.settings.EnableSkylighting;
		if (Util::Widgets::Checkbox("Enabled", &a_skylighting.settings.EnableSkylighting))
			ApplySkylightingRuntimeEnabledChange(a_skylighting, previousEnabled);

		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::Text("Toggle Skylighting at runtime. Off stops updates and shading but keeps shaders and hooks loaded.");
			ImGui::Text("The performance profiler compares against this Off state, not against a lower Skylighting preset.");
		}
		if (a_skylighting.resourceRebuildFailed.load(std::memory_order_acquire))
			ImGui::TextWrapped("%s", a_skylighting.GetPerformanceCostMeasurementWaitText());
	}

	float GetPresetProbeFieldSize(const SkylightingPerformancePreset& a_preset)
	{
		return ClampProbeFieldSize(a_preset.ProbeFieldSizeCells * Skylighting::Settings::kWorldCellSize);
	}

	bool MatchesSkylightingPerformancePreset(
		const Skylighting& a_skylighting,
		const SkylightingPerformancePreset& a_preset)
	{
		const auto& settings = a_skylighting.settings;
		const uint probeGridQuality = ClampProbeGridQuality(settings.ProbeGridQuality);
		const uint probeDepth = GetProbeGridPreset(probeGridQuality).Depth;
		const float probeFieldSizeTolerance = Skylighting::Settings::kWorldCellSize * 0.01f;

		// Keep the selected quality profile visible while the independent runtime master switch is off.
		return probeGridQuality == a_preset.ProbeGridQuality &&
		       settings.EnableReducedUpdateFrequency == a_preset.EnableReducedUpdateFrequency &&
		       ClampUpdateInterval(settings.OcclusionUpdateInterval) == a_preset.OcclusionUpdateInterval &&
		       ClampProbeUpdateIntervalAgainstOcclusion(settings, settings.ProbeUpdateInterval) == a_preset.ProbeUpdateInterval &&
		       settings.EnableIncrementalProbeUpdates == a_preset.EnableIncrementalProbeUpdates &&
		       settings.IncludeMarkedRoofOccluders == a_preset.IncludeMarkedRoofOccluders &&
		       ClampStableSliceCount(settings.StableSliceCount, probeDepth) == a_preset.StableSliceCount &&
		       std::abs(ClampProbeFieldSize(settings.ProbeFieldSize) - GetPresetProbeFieldSize(a_preset)) <= probeFieldSizeTolerance;
	}

	void ApplySkylightingRuntimeSettingsChange(Skylighting& a_skylighting, uint a_previousProbeGridQuality)
	{
		NormalizeSettingsForRuntime(a_skylighting.settings);
		a_skylighting.settings.ProbeUpdateInterval = ClampProbeUpdateIntervalAgainstOcclusion(a_skylighting.settings, a_skylighting.settings.ProbeUpdateInterval);
		a_skylighting.QueueResetSkylighting(a_previousProbeGridQuality != a_skylighting.settings.ProbeGridQuality);
	}

	void ApplySkylightingPerformancePreset(
		Skylighting& a_skylighting,
		const SkylightingPerformancePreset& a_preset)
	{
		// Profiles tune quality only; preserve the independent runtime master switch.
		const bool runtimeEnabled = a_skylighting.settings.EnableSkylighting;
		const uint previousProbeGridQuality = a_skylighting.settings.ProbeGridQuality;
		auto& settings = a_skylighting.settings;

		settings.ProbeGridQuality = ClampProbeGridQuality(a_preset.ProbeGridQuality);
		settings.EnableReducedUpdateFrequency = a_preset.EnableReducedUpdateFrequency;
		settings.OcclusionUpdateInterval = ClampUpdateInterval(a_preset.OcclusionUpdateInterval);
		settings.ProbeUpdateInterval = ClampProbeUpdateIntervalAgainstOcclusion(settings, a_preset.ProbeUpdateInterval);
		settings.EnableIncrementalProbeUpdates = a_preset.EnableIncrementalProbeUpdates;
		settings.IncludeMarkedRoofOccluders = a_preset.IncludeMarkedRoofOccluders;
		settings.StableSliceCount = ClampStableSliceCount(a_preset.StableSliceCount, GetProbeGridPreset(settings.ProbeGridQuality).Depth);
		settings.ProbeFieldSize = GetPresetProbeFieldSize(a_preset);
		settings.EnableSkylighting = runtimeEnabled;

		ApplySkylightingRuntimeSettingsChange(a_skylighting, previousProbeGridQuality);
	}

	void DrawSkylightingPerformancePresetButtons(Skylighting& a_skylighting, const char* a_tableId)
	{
		MenuUI::FeaturePresets::Draw(a_skylighting, a_tableId, [](std::string_view name) -> std::string_view {
			for (const auto& preset : kSkylightingPerformancePresets)
				if (name == preset.Name)
					return preset.Description;
			return {};
		});
	}

	void DrawSkylightingReceiverCulling(Skylighting& a_skylighting)
	{
		Util::Widgets::Checkbox("Cull Unused Skylighting Occluders", &a_skylighting.settings.EnableReceiverCulling);
		if (auto tooltip = Util::HoverTooltipWrapper())
			ImGui::Text("Skips static objects that cannot shade the probe slices being updated. Broad captures, moving grids and animated objects retain full coverage.");
		if (a_skylighting.receiverCullingUnsupported)
			ImGui::TextDisabled("Full capture retained: projection compatibility check failed.");
	}

	void DrawSkylightingUpdatePerformanceSettings(Skylighting& a_skylighting)
	{
		auto& settings = a_skylighting.settings;

		Util::Widgets::Checkbox("Enable Reduced Update Frequency", &settings.EnableReducedUpdateFrequency);

		NormalizeSettingsForRuntime(settings);
		uint stableSliceCount = ClampStableSliceCount(settings.StableSliceCount, a_skylighting.probeArrayDims[2]);
		settings.StableSliceCount = stableSliceCount;

		ImGui::BeginDisabled(!settings.EnableReducedUpdateFrequency);
		{
			int occlusionIntervalUI = static_cast<int>(settings.OcclusionUpdateInterval);
			if (Util::Widgets::SliderInt("Occlusion Update Interval", &occlusionIntervalUI, 1, 16)) {
				settings.OcclusionUpdateInterval = ClampUpdateInterval(static_cast<uint>(occlusionIntervalUI));
				settings.ProbeUpdateInterval = ClampProbeUpdateIntervalAgainstOcclusion(settings, settings.ProbeUpdateInterval);
			}

			settings.ProbeUpdateInterval = ClampProbeUpdateIntervalAgainstOcclusion(settings, settings.ProbeUpdateInterval);
			const int minProbeIntervalUI = static_cast<int>(ClampUpdateInterval(settings.OcclusionUpdateInterval));
			int probeIntervalUI = static_cast<int>(settings.ProbeUpdateInterval);
			if (Util::Widgets::SliderInt("Probe Update Interval", &probeIntervalUI, minProbeIntervalUI, 16))
				settings.ProbeUpdateInterval = ClampProbeUpdateIntervalAgainstOcclusion(settings, static_cast<uint>(probeIntervalUI));
		}
		ImGui::EndDisabled();
		NormalizeSettingsForRuntime(settings);

		const bool previousIncrementalProbeUpdates = settings.EnableIncrementalProbeUpdates;
		if (Util::Widgets::Checkbox("Enable Incremental Probe Updates", &settings.EnableIncrementalProbeUpdates) &&
			previousIncrementalProbeUpdates != settings.EnableIncrementalProbeUpdates) {
			ResetProbeUpdateWindow(a_skylighting);
		}

		ImGui::BeginDisabled(!settings.EnableIncrementalProbeUpdates);
		DrawSkylightingReceiverCulling(a_skylighting);
		{
			int stableSliceCountUI = static_cast<int>(stableSliceCount);
			if (Util::Widgets::SliderInt("Stable Slice Count", &stableSliceCountUI, 1, static_cast<int>(a_skylighting.probeArrayDims[2]))) {
				const uint nextStableSliceCount = ClampStableSliceCount(static_cast<uint>(stableSliceCountUI), a_skylighting.probeArrayDims[2]);
				if (settings.StableSliceCount != nextStableSliceCount) {
					settings.StableSliceCount = nextStableSliceCount;
					ResetProbeUpdateWindow(a_skylighting);
				}
			}
		}
		ImGui::EndDisabled();

		float probeFieldSizeCells = ClampProbeFieldSize(settings.ProbeFieldSize) / Skylighting::Settings::kWorldCellSize;
		if (Util::Widgets::SliderFloat("Skylighting Distance", &probeFieldSizeCells, Skylighting::Settings::kMinProbeFieldSizeCells, Skylighting::Settings::kMaxProbeFieldSizeCells, "%.1f cells", ImGuiSliderFlags_AlwaysClamp)) {
			settings.ProbeFieldSize = ClampProbeFieldSize(probeFieldSizeCells * Skylighting::Settings::kWorldCellSize);
			a_skylighting.QueueResetSkylighting();
		}
	}

	template <class T>
	void LoadIfPresent(const json& a_json, const char* a_key, T& a_value)
	{
		if (auto it = a_json.find(a_key); it != a_json.end() && !it->is_null())
			a_value = it->get<T>();
	}

	RE::NiPointer<RE::BSGeometry> GetActivePrecipitationObject(RE::Precipitation* a_precip)
	{
		if (!a_precip)
			return nullptr;
		if (a_precip->currentPrecip)
			return a_precip->currentPrecip;
		return a_precip->lastPrecip;
	}

	RE::BSParticleShaderRainEmitter* GetRainEmitter(const RE::NiPointer<RE::BSGeometry>& a_precipObject)
	{
		if (!a_precipObject)
			return nullptr;

		auto* shaderProp = a_precipObject->GetGeometryRuntimeData().shaderProperty.get();
		auto* particleShaderProperty = netimmerse_cast<RE::BSParticleShaderProperty*>(shaderProp);
		if (!particleShaderProperty || !particleShaderProperty->particleEmitter)
			return nullptr;

		return static_cast<RE::BSParticleShaderRainEmitter*>(particleShaderProperty->particleEmitter);
	}
}

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	Skylighting::Settings,
	MaxZenith,
	MinDiffuseVisibility,
	MinSpecularVisibility,
	ProbeFieldSize,
	ProbeGridQuality,
	EnableSkylighting,
	EnableIncrementalProbeUpdates,
	EnableReceiverCulling,
	StableSliceCount,
	EnableReducedUpdateFrequency,
	OcclusionUpdateInterval,
	ProbeUpdateInterval,
	IncludeMarkedRoofOccluders)

void Skylighting::LoadSettings(json& o_json)
{
	const auto previous = settings;
	ApplyPlatformDefaults(settings);

	LoadIfPresent(o_json, "MaxZenith", settings.MaxZenith);
	LoadIfPresent(o_json, "MinDiffuseVisibility", settings.MinDiffuseVisibility);
	LoadIfPresent(o_json, "MinSpecularVisibility", settings.MinSpecularVisibility);
	LoadIfPresent(o_json, "ProbeFieldSize", settings.ProbeFieldSize);
	LoadIfPresent(o_json, "ProbeGridQuality", settings.ProbeGridQuality);
	LoadIfPresent(o_json, "EnableSkylighting", settings.EnableSkylighting);
	LoadIfPresent(o_json, "EnableIncrementalProbeUpdates", settings.EnableIncrementalProbeUpdates);
	LoadIfPresent(o_json, "EnableReceiverCulling", settings.EnableReceiverCulling);
	LoadIfPresent(o_json, "StableSliceCount", settings.StableSliceCount);
	LoadIfPresent(o_json, "EnableReducedUpdateFrequency", settings.EnableReducedUpdateFrequency);
	LoadIfPresent(o_json, "OcclusionUpdateInterval", settings.OcclusionUpdateInterval);
	LoadIfPresent(o_json, "ProbeUpdateInterval", settings.ProbeUpdateInterval);
	LoadIfPresent(o_json, "IncludeMarkedRoofOccluders", settings.IncludeMarkedRoofOccluders);

	NormalizeSettingsForRuntime(settings);
	if (previous.ProbeGridQuality != settings.ProbeGridQuality ||
		previous.EnableSkylighting != settings.EnableSkylighting ||
		previous.ProbeFieldSize != settings.ProbeFieldSize ||
		previous.MaxZenith != settings.MaxZenith ||
		previous.IncludeMarkedRoofOccluders != settings.IncludeMarkedRoofOccluders) {
		QueueResetSkylighting(previous.ProbeGridQuality != settings.ProbeGridQuality);
	}
}

void Skylighting::SaveSettings(json& o_json)
{
	NormalizeSettingsForRuntime(settings);
	o_json = settings;
}

void Skylighting::RestoreDefaultSettings()
{
	const uint previousProbeGridQuality = settings.ProbeGridQuality;
	ApplyPlatformDefaults(settings);
	ApplySkylightingRuntimeSettingsChange(*this, previousProbeGridQuality);
	MenuUI::FeaturePresets::Apply(*this, "Automatic");
}

void Skylighting::ApplyProbeGridQuality()
{
	settings.ProbeGridQuality = ClampProbeGridQuality(settings.ProbeGridQuality);
	const auto& preset = GetProbeGridPreset(settings.ProbeGridQuality);
	probeArrayDims[0] = preset.Width;
	probeArrayDims[1] = preset.Height;
	probeArrayDims[2] = preset.Depth;
	settings.StableSliceCount = ClampStableSliceCount(settings.StableSliceCount, probeArrayDims[2]);
}

void Skylighting::QueueResetSkylighting(bool rebuild)
{
	if (rebuild || resourceRebuildFailed.load(std::memory_order_acquire))
		queuedRebuildSkylighting.store(true, std::memory_order_release);
	queuedResetSkylighting.store(true, std::memory_order_release);
}

bool Skylighting::HasPendingReset() const
{
	return queuedResetSkylighting.load(std::memory_order_acquire) || queuedRebuildSkylighting.load(std::memory_order_acquire) ||
	       resourceRebuildFailed.load(std::memory_order_acquire);
}

void Skylighting::EarlyPrepass()
{
	auto* state = globals::state;
	if (!HasPendingReset() || !state || runtimeSettingsFrame == state->frameCount)
		return;
	runtimeSettingsFrame = state->frameCount;
	if (Util::IsRuntimeToggleBlocked(state))
		return;
	Util::RendererOwnership ownership(Util::GetRendererContextLock(globals::game::renderer, globals::d3d::context));
	if (!ownership)
		return;
	inOcclusion = false;
	if (queuedRebuildSkylighting.load(std::memory_order_acquire)) {
		if (!globals::d3d::device)
			return;
		SetupResources();
	} else if (!resourceRebuildFailed.load(std::memory_order_acquire))
		ResetSkylighting();
	// A reset after world publication must revoke its probe-dispatch permission.
	if (probeUpdateBufferEnabled)
		state->UpdateFeatureData(true);
}

bool Skylighting::UpdateInteriorState()
{
	const bool interior = Util::IsInterior();
	if (previousInteriorState && *previousInteriorState != interior)
		QueueResetSkylighting();
	previousInteriorState = interior;
	return interior;
}

void Skylighting::ResetSkylighting()
{
	receiverCamera = nullptr;
	receiverCapture.reset();
	worldProbeGrid.reset();
	occlusionCullBelowZ.reset();
	// Consume before clearing so a loading event during the reset remains queued.
	queuedResetSkylighting.exchange(false, std::memory_order_acq_rel);
	needsOcclusionRefresh = true;
	zenithValid = false;
	zenithEyePending = false;
	zenithFrame = false;

	auto context = globals::d3d::context;
	if (!context ||
		!texProbeArray || !texProbeArray->srv.get() || !texProbeArray->uav.get() ||
		!texAccumFramesArray || !texAccumFramesArray->srv.get() || !texAccumFramesArray->uav.get() ||
		!texShadowBitmask || !texShadowBitmask->srv.get() || !texShadowBitmask->uav.get() ||
		!texShadowVisibility || !texShadowVisibility->srv.get() || !texShadowVisibility->uav.get()) {
		QueueResetSkylighting();
		return;
	}

	winrt::com_ptr<ID3D11ShaderResourceView> previousProbes, previousCoverage, previousVisibility;
	context->PSGetShaderResources(50, 1, previousProbes.put());
	context->PSGetShaderResources(51, 1, previousCoverage.put());
	context->PSGetShaderResources(53, 1, previousVisibility.put());
	const SKSE::stl::scope_exit restoreBindings([&]() noexcept {
		auto* probes = previousProbes.get();
		auto* coverage = previousCoverage.get();
		auto* visibility = previousVisibility.get();
		context->PSSetShaderResources(50, 1, &probes);
		context->PSSetShaderResources(51, 1, &coverage);
		context->PSSetShaderResources(53, 1, &visibility);
	});
	std::array<ID3D11ShaderResourceView*, 2> nullPixelSRVs{};
	context->PSSetShaderResources(50, 1, nullPixelSRVs.data());
	context->PSSetShaderResources(51, 1, nullPixelSRVs.data());
	context->PSSetShaderResources(53, 1, nullPixelSRVs.data() + 1);

	// D3D11 does not initialize newly allocated textures. A neutral SH clear keeps
	// rebuilds deterministic instead of exposing stale or undefined probe data.
	constexpr float unitSH[4] = { 3.5449077f, 0.0f, 0.0f, 0.0f };
	context->ClearUnorderedAccessViewFloat(texProbeArray->uav.get(), unitSH);

	constexpr UINT unknownState = kCoverageUnknown << kProbeCoverageShift;
	constexpr UINT clearState[4] = { unknownState, unknownState, unknownState, unknownState };
	// Reset confidence and jitter while roof coverage remains unknown until captured.
	context->ClearUnorderedAccessViewUint(texAccumFramesArray->uav.get(), clearState);

	ClearShadowHistory();

	ResetProbeUpdateWindow(*this);
	forcedFullUpdateFrames = kProbeHistoryWarmupUpdates;
	lastOcclusionRenderFrame.reset();
	lastOcclusionScheduleFrame.reset();
	occlusionScheduleCount = 0;
	lastProbeUpdateCapture.reset();
	lastProbeUpdateFrame.reset();
	occlusionCaptureCorner = 0;
	nextOcclusionCorner = 0;
	forceProbeUpdateThisFrame = true;
}

void Skylighting::ClearShadowHistory()
{
	auto context = globals::d3d::context;
	// New probes stay fully lit until accepted samples replace their history.
	// Clearing to zero would make the first valid sample appear only 1/32 visible.
	UINT clearLit[4] = { UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX };
	context->ClearUnorderedAccessViewUint(texShadowBitmask->uav.get(), clearLit);

	float clearVisibility[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
	context->ClearUnorderedAccessViewFloat(texShadowVisibility->uav.get(), clearVisibility);

	shadowHistoryNeedsReset = false;
}

void Skylighting::SetPerformanceCostMeasurementEnabled(bool a_enabled)
{
	const bool previousEnabled = settings.EnableSkylighting;
	settings.EnableSkylighting = a_enabled;
	ApplySkylightingRuntimeEnabledChange(*this, previousEnabled);
}

bool Skylighting::IsPerformanceCostMeasurementReady() const
{
	return !Util::IsRuntimeToggleBlocked(globals::state) &&
	       !HasPendingReset();
}

bool Skylighting::IsPerformanceCostMeasurementEnabled() const
{
	return IsRuntimeActive();
}

const char* Skylighting::GetPerformanceCostMeasurementWaitText() const
{
	if (resourceRebuildFailed.load(std::memory_order_acquire))
		return "Skylighting rebuild failed. Rebuild or change probe quality to retry.";
	return "Waiting for Skylighting state to settle";
}

double Skylighting::GetPerformanceCostMeasurementSettleSeconds(bool a_targetEnabled) const
{
	return a_targetEnabled ? 5.0 : 1.0;
}

json Skylighting::CapturePerformanceCostMeasurementState() const
{
	return settings;
}

void Skylighting::RestorePerformanceCostMeasurementState(const json& a_state)
{
	if (!a_state.is_object())
		return;

	const uint previousProbeGridQuality = settings.ProbeGridQuality;
	settings = a_state.get<Settings>();
	ApplySkylightingRuntimeSettingsChange(*this, previousProbeGridQuality);
}

std::vector<std::string> Skylighting::GetPerformancePresetNames() const
{
	std::vector<std::string> names;
	for (const auto& preset : kSkylightingPerformancePresets)
		names.emplace_back(preset.Name);
	return names;
}

std::string Skylighting::GetPerformancePresetName() const
{
	for (const auto& preset : kSkylightingPerformancePresets)
		if (MatchesSkylightingPerformancePreset(*this, preset))
			return preset.Name;
	return {};
}

bool Skylighting::ApplyPerformancePreset(std::string_view a_name)
{
	for (const auto& preset : kSkylightingPerformancePresets) {
		if (a_name == preset.Name) {
			ApplySkylightingPerformancePreset(*this, preset);
			return true;
		}
	}
	return false;
}

void Skylighting::DrawSettings()
{
	MenuUI::SettingsPage page("Skylighting", {
												 { "quality", "Quality", "Choose a preset, then balance probe detail and coverage.", "Preset and probe resolution", true, true, "Choose detail and coverage" },
												 { "coverage", "Coverage", "Set how far skylighting reaches.", "Skylight reach and occlusion", true, true, nullptr },
												 { "updates", "Updates", "Balance refresh speed and work per frame.", "Update intervals and probe slices", true, true, nullptr },
												 { "look", "Look", "Refine visibility and the direction of shadowing.", "Visibility and direction", true, true, "Refine the shared picture" },
											 });

	if (page.Is("quality")) {
		DrawSkylightingPerformancePresetButtons(*this, "SkylightingSettingsPerformancePresetButtons");
	}
	if (page.Is("look")) {
		Util::Widgets::SliderFloat("Diffuse Min Visibility", &settings.MinDiffuseVisibility, 0.01f, 1.f, "%.2f");
		Util::AddTooltip("Minimum brightness allowed in sheltered areas. Higher values lighten dark corners and covered surfaces.");
		Util::Widgets::SliderFloat("Specular Min Visibility", &settings.MinSpecularVisibility, 0.01f, 1.f, "%.2f");
		Util::AddTooltip("Minimum sky reflection allowed under cover. Higher values keep sheltered surfaces shinier.");
		if (Util::Widgets::Checkbox("Include Marked Roof Occluders", &settings.IncludeMarkedRoofOccluders))
			QueueResetSkylighting();
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::Text("Darken skylighting under specially marked roofs. Hidden helper objects may rarely add unwanted dark patches.");
	}
	if (page.Is("quality")) {
		if (ImGui::Button("Rebuild Skylighting"))
			QueueResetSkylighting();

		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::Text("Changes below require rebuilding, a loading screen, or moving away from the current location to apply.");

		MenuUI::SectionPanelScope sectionPanels;
		MenuUI::SectionHeading("Probe resolution");

		settings.ProbeGridQuality = ClampProbeGridQuality(settings.ProbeGridQuality);

		int probeGridQualityUI = static_cast<int>(settings.ProbeGridQuality);
		std::vector<const char*> qualityLabels;
		for (const auto& preset : kProbeGridPresets)
			qualityLabels.push_back(preset.Label);
		MenuUI::ChoiceSetting("Probe Grid Quality", &probeGridQualityUI, qualityLabels.data(), static_cast<int>(qualityLabels.size()));
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::Text("Main quality/performance switch. Performance is fastest; Quality is most detailed.");

		probeGridQualityUI = std::max(0, std::min(probeGridQualityUI, static_cast<int>(kProbeGridPresets.size() - 1)));
		if (settings.ProbeGridQuality != static_cast<uint>(probeGridQualityUI)) {
			const uint previousProbeGridQuality = settings.ProbeGridQuality;
			settings.ProbeGridQuality = static_cast<uint>(probeGridQualityUI);
			ApplySkylightingRuntimeSettingsChange(*this, previousProbeGridQuality);
		}
		ImGui::Text("Active Probe Grid: %u x %u x %u", probeArrayDims[0], probeArrayDims[1], probeArrayDims[2]);
	}
	if (page.Is("updates")) {
		MenuUI::SectionPanelScope sectionPanels;
		MenuUI::SectionHeading("Refresh frequency");
		Util::Widgets::Checkbox("Enable Reduced Update Frequency", &settings.EnableReducedUpdateFrequency);
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::Text("Updates skylighting less often to save work. On may react more slowly to movement and scene changes; off refreshes it every frame.");

		NormalizeSettingsForRuntime(settings);
		uint stableSliceCount = ClampStableSliceCount(settings.StableSliceCount, probeArrayDims[2]);
		settings.StableSliceCount = stableSliceCount;
		bool usesIncrementalProbeSlices = UsesIncrementalProbeSlices(settings, probeArrayDims[2]);

		ImGui::BeginDisabled(!settings.EnableReducedUpdateFrequency);
		{
			int occlusionIntervalUI = static_cast<int>(settings.OcclusionUpdateInterval);
			if (Util::Widgets::SliderInt("Occlusion Update Interval", &occlusionIntervalUI, 1, 16)) {
				settings.OcclusionUpdateInterval = ClampUpdateInterval(static_cast<uint>(occlusionIntervalUI));
				settings.ProbeUpdateInterval = ClampProbeUpdateIntervalAgainstOcclusion(settings, settings.ProbeUpdateInterval);
			}
			if (auto _tt = Util::HoverTooltipWrapper())
				ImGui::Text("How often skylight shadowing refreshes. 1 = every frame. Higher = faster, but slower reaction.");

			settings.ProbeUpdateInterval = ClampProbeUpdateIntervalAgainstOcclusion(settings, settings.ProbeUpdateInterval);
			const int minProbeIntervalUI = static_cast<int>(ClampUpdateInterval(settings.OcclusionUpdateInterval));
			int probeIntervalUI = static_cast<int>(settings.ProbeUpdateInterval);
			if (Util::Widgets::SliderInt("Probe Update Interval", &probeIntervalUI, minProbeIntervalUI, 16))
				settings.ProbeUpdateInterval = ClampProbeUpdateIntervalAgainstOcclusion(settings, static_cast<uint>(probeIntervalUI));
			if (auto _tt = Util::HoverTooltipWrapper())
				ImGui::Text(usesIncrementalProbeSlices ?
								"With gradual updates enabled, lighting refreshes as each new shadow region becomes ready. It cannot update faster than the shadow checks." :
								"Skylight refresh interval: 1 = every frame. Higher saves work but reacts slower. Minimum equals Occlusion Update Interval.");
		}
		ImGui::EndDisabled();
		NormalizeSettingsForRuntime(settings);

		if (settings.EnableReducedUpdateFrequency) {
			ImGui::Text("Occlusion refresh cadence: every %u frame(s)", settings.OcclusionUpdateInterval);
			if (usesIncrementalProbeSlices)
				ImGui::Text("Probe refresh cadence: each fresh occlusion quadrant");
			else
				ImGui::Text("Probe refresh cadence: every %u frame(s)", GetProbeUpdateInterval(settings));
		}

		MenuUI::SectionHeading("Work per frame");
		{
			const bool previousIncrementalProbeUpdates = settings.EnableIncrementalProbeUpdates;
			if (Util::Widgets::Checkbox("Enable Incremental Probe Updates", &settings.EnableIncrementalProbeUpdates) &&
				previousIncrementalProbeUpdates != settings.EnableIncrementalProbeUpdates) {
				ResetProbeUpdateWindow(*this);
			}
		}
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::Text("Spreads lighting updates across several frames to reduce sudden workloads. Off updates the whole area at once; on may take longer to settle.");

		ImGui::BeginDisabled(!settings.EnableIncrementalProbeUpdates);
		DrawSkylightingReceiverCulling(*this);
		{
			int stableSliceCountUI = static_cast<int>(stableSliceCount);
			if (Util::Widgets::SliderInt("Stable Slice Count", &stableSliceCountUI, 1, static_cast<int>(probeArrayDims[2]))) {
				const uint nextStableSliceCount = ClampStableSliceCount(static_cast<uint>(stableSliceCountUI), probeArrayDims[2]);
				if (settings.StableSliceCount != nextStableSliceCount) {
					settings.StableSliceCount = nextStableSliceCount;
					ResetProbeUpdateWindow(*this);
				}
			}
			if (auto _tt = Util::HoverTooltipWrapper())
				ImGui::Text("Lower = smoother performance but takes longer to settle. Higher = reacts faster with more cost.");
		}
		ImGui::EndDisabled();
		usesIncrementalProbeSlices = UsesIncrementalProbeSlices(settings, probeArrayDims[2]);
		const uint stableSliceBatches = (probeArrayDims[2] + settings.StableSliceCount - 1) / settings.StableSliceCount;
		const uint skyRefreshFrames = usesIncrementalProbeSlices ?
		                                  stableSliceBatches * kOcclusionCornerCount * GetOcclusionUpdateInterval(settings) :
		                                  GetProbeUpdateInterval(settings);
		const uint stableRefreshFrames = (skyRefreshFrames * kZenithCaptureInterval + kZenithCaptureInterval - 2) / (kZenithCaptureInterval - 1);
		ImGui::Text("Stable probe field full refresh: ~%u frame(s)", stableRefreshFrames);
	}
	if (page.Is("coverage")) {
		float probeFieldSizeCells = ClampProbeFieldSize(settings.ProbeFieldSize) / Skylighting::Settings::kWorldCellSize;
		if (Util::Widgets::SliderFloat("Skylighting Distance", &probeFieldSizeCells, Skylighting::Settings::kMinProbeFieldSizeCells, Skylighting::Settings::kMaxProbeFieldSizeCells, "%.1f cells", ImGuiSliderFlags_AlwaysClamp)) {
			settings.ProbeFieldSize = ClampProbeFieldSize(probeFieldSizeCells * Skylighting::Settings::kWorldCellSize);
			QueueResetSkylighting();
		}
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::Text("Sets the total camera-centered skylighting probe field width. Balanced uses 3.2 cells; Performance uses 2.5 cells.");
			ImGui::Text("Effective reach is about half this value from the camera.");
			ImGui::Text("Higher reaches farther but spreads the same probe grid over more space, softening local detail.");
			ImGui::Text("Raise Probe Grid Quality too if you want more reach without losing as much detail.");
		}
	}
	if (page.Is("look")) {
		ImGui::Separator();
		if (Util::Widgets::SliderAngle("Max Zenith Angle", &settings.MaxZenith, 0, 90))
			NormalizeSettingsForRuntime(settings);
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::Text("Smaller angles create a more focused top-down shadow.");
	}
}

void Skylighting::DrawPerformanceSettings(bool a_advanced)
{
	DrawSkylightingRuntimeToggle(*this);
	DrawSkylightingPerformancePresetButtons(*this, "SkylightingPerformancePresetButtons");

	if (!a_advanced) {
		return;
	}

	settings.ProbeGridQuality = ClampProbeGridQuality(settings.ProbeGridQuality);

	int probeGridQualityUI = static_cast<int>(settings.ProbeGridQuality);
	if (auto combo = Util::Widgets::ComboBox("Probe Grid Quality", GetProbeGridPreset(settings.ProbeGridQuality).Label)) {
		for (uint quality = 0; quality < kProbeGridPresets.size(); quality++) {
			const bool isSelected = (probeGridQualityUI == static_cast<int>(quality));
			if (ImGui::Selectable(kProbeGridPresets[quality].Label, isSelected))
				probeGridQualityUI = static_cast<int>(quality);
			if (isSelected)
				ImGui::SetItemDefaultFocus();
		}
	}

	probeGridQualityUI = std::max(0, std::min(probeGridQualityUI, static_cast<int>(kProbeGridPresets.size() - 1)));
	if (settings.ProbeGridQuality != static_cast<uint>(probeGridQualityUI)) {
		const uint previousProbeGridQuality = settings.ProbeGridQuality;
		settings.ProbeGridQuality = static_cast<uint>(probeGridQualityUI);
		ApplySkylightingRuntimeSettingsChange(*this, previousProbeGridQuality);
	}
	ImGui::Text("Active Probe Grid: %u x %u x %u", probeArrayDims[0], probeArrayDims[1], probeArrayDims[2]);

	MenuUI::SectionPanelScope sectionPanels;
	MenuUI::SectionHeading("Update Work");
	DrawSkylightingUpdatePerformanceSettings(*this);
}

json Skylighting::CapturePerformanceSettingsState() const
{
	return {
		{ "EnableSkylighting", settings.EnableSkylighting },
		{ "ProbeFieldSize", settings.ProbeFieldSize },
		{ "ProbeGridQuality", settings.ProbeGridQuality },
		{ "EnableIncrementalProbeUpdates", settings.EnableIncrementalProbeUpdates },
		{ "EnableReceiverCulling", settings.EnableReceiverCulling },
		{ "StableSliceCount", settings.StableSliceCount },
		{ "EnableReducedUpdateFrequency", settings.EnableReducedUpdateFrequency },
		{ "OcclusionUpdateInterval", settings.OcclusionUpdateInterval },
		{ "ProbeUpdateInterval", settings.ProbeUpdateInterval }
	};
}

void Skylighting::SetupResources()
{
	receiverCamera = nullptr;
	receiverCapture.reset();
	worldProbeGrid.reset();
	occlusionCullBelowZ.reset();
	auto renderer = globals::game::renderer;
	auto device = globals::d3d::device;
	if (!renderer || !device || !globals::d3d::context) {
		QueueResetSkylighting(true);
		return;
	}
	auto& precipitationOcclusion = renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kPRECIPITATION_OCCLUSION_MAP];
	if (!precipitationOcclusion.texture || !precipitationOcclusion.depthSRV || !precipitationOcclusion.views[0]) {
		QueueResetSkylighting(true);
		return;
	}
	queuedRebuildSkylighting.exchange(false, std::memory_order_acq_rel);
	try {
		const auto& preset = GetProbeGridPreset(settings.ProbeGridQuality);
		std::unique_ptr<Texture2D> occlusion, zenithOcclusion;
		std::unique_ptr<Texture3D> probes, accumulation, shadowBitmask, shadowVisibility;
		winrt::com_ptr<ID3D11SamplerState> sampler;

		{
			D3D11_TEXTURE2D_DESC texDesc{};
			D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc = {};
			D3D11_DEPTH_STENCIL_VIEW_DESC dsvDesc = {};

			REX::W32::AsReal(precipitationOcclusion.texture)->GetDesc(&texDesc);
			REX::W32::AsReal(precipitationOcclusion.depthSRV)->GetDesc(&srvDesc);
			REX::W32::AsReal(precipitationOcclusion.views[0])->GetDesc(&dsvDesc);

			occlusion = CreateOcclusionTexture(texDesc, srvDesc, dsvDesc, "Skylighting::Occlusion");
			zenithOcclusion = CreateOcclusionTexture(texDesc, srvDesc, dsvDesc, "Skylighting::ZenithOcclusion");
		}

		{
			D3D11_TEXTURE3D_DESC texDesc{
				.Width = preset.Width,
				.Height = preset.Height,
				.Depth = preset.Depth,
				.MipLevels = 1,
				.Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
				.Usage = D3D11_USAGE_DEFAULT,
				.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS,
				.CPUAccessFlags = 0,
				.MiscFlags = 0
			};
			D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc = {
				.Format = texDesc.Format,
				.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE3D,
				.Texture3D = {
					.MostDetailedMip = 0,
					.MipLevels = texDesc.MipLevels }
			};
			D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc = {
				.Format = texDesc.Format,
				.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE3D,
				.Texture3D = {
					.MipSlice = 0,
					.FirstWSlice = 0,
					.WSize = texDesc.Depth }
			};

			probes = std::make_unique<Texture3D>(texDesc, "Skylighting::ProbeArray");
			probes->CreateSRV(srvDesc);
			probes->CreateUAV(uavDesc);

			// Pack eight confidence bits, five shadow-jitter bits and two roof-coverage bits.
			texDesc.Format = srvDesc.Format = uavDesc.Format = DXGI_FORMAT_R16_UINT;

			accumulation = std::make_unique<Texture3D>(texDesc, "Skylighting::AccumFramesArray");
			accumulation->CreateSRV(srvDesc);
			accumulation->CreateUAV(uavDesc);

			texDesc.Format = srvDesc.Format = uavDesc.Format = DXGI_FORMAT_R32_UINT;

			shadowBitmask = std::make_unique<Texture3D>(texDesc, "Skylighting::ShadowBitmask");
			shadowBitmask->CreateSRV(srvDesc);
			shadowBitmask->CreateUAV(uavDesc);

			texDesc.Format = srvDesc.Format = uavDesc.Format = DXGI_FORMAT_R8_UNORM;

			shadowVisibility = std::make_unique<Texture3D>(texDesc, "Skylighting::ShadowVisibility");
			shadowVisibility->CreateSRV(srvDesc);
			shadowVisibility->CreateUAV(uavDesc);
		}

		{
			D3D11_SAMPLER_DESC samplerDesc = {};
			samplerDesc.Filter = D3D11_FILTER_COMPARISON_MIN_MAG_MIP_LINEAR;  // Use comparison filtering
			samplerDesc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;               // Address mode (Clamp for shadow maps)
			samplerDesc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
			samplerDesc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
			samplerDesc.ComparisonFunc = D3D11_COMPARISON_LESS_EQUAL;  // Comparison function
			samplerDesc.MinLOD = 0;
			samplerDesc.MaxLOD = D3D11_FLOAT32_MAX;
			DX::ThrowIfFailed(device->CreateSamplerState(&samplerDesc, sampler.put()));
			Util::SetResourceName(sampler.get(), "Skylighting::ComparisonSampler");
		}

		// Publish only complete replacements; failed allocations retain the active grid.
		delete std::exchange(texOcclusion, occlusion.release());
		delete std::exchange(texZenithOcclusion, zenithOcclusion.release());
		delete std::exchange(texProbeArray, probes.release());
		delete std::exchange(texAccumFramesArray, accumulation.release());
		delete std::exchange(texShadowBitmask, shadowBitmask.release());
		delete std::exchange(texShadowVisibility, shadowVisibility.release());
		comparisonSampler = std::move(sampler);
		ApplyProbeGridQuality();
		if (resourceDevice != device)
			probeUpdateCompute = nullptr;
		resourceDevice = device;
		resourceRebuildFailed.store(false, std::memory_order_release);
		ResetSkylighting();
		if (!probeUpdateCompute)
			CompileComputeShaders();
	} catch (const std::exception&) {
		// Keep sampling disabled until an explicit request retries the failed rebuild.
		resourceRebuildFailed.store(true, std::memory_order_release);
		queuedResetSkylighting.store(true, std::memory_order_release);
	}
}

void Skylighting::SetupRenderTargetResources()
{
	worldProbeGrid.reset();
	occlusionCullBelowZ.reset();
	auto renderer = globals::game::renderer;
	auto device = globals::d3d::device;
	if (resourceDevice != device || !texProbeArray || !texAccumFramesArray ||
		!texShadowBitmask || !texShadowVisibility || !comparisonSampler) {
		SetupResources();
		return;
	}
	if (!renderer || !device || !globals::d3d::context) {
		QueueResetSkylighting(true);
		return;
	}
	auto& precipitationOcclusion = renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kPRECIPITATION_OCCLUSION_MAP];
	if (!precipitationOcclusion.texture || !precipitationOcclusion.depthSRV || !precipitationOcclusion.views[0]) {
		QueueResetSkylighting(true);
		return;
	}
	try {
		D3D11_TEXTURE2D_DESC texDesc{};
		D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc = {};
		D3D11_DEPTH_STENCIL_VIEW_DESC dsvDesc = {};

		REX::W32::AsReal(precipitationOcclusion.texture)->GetDesc(&texDesc);
		REX::W32::AsReal(precipitationOcclusion.depthSRV)->GetDesc(&srvDesc);
		REX::W32::AsReal(precipitationOcclusion.views[0])->GetDesc(&dsvDesc);

		auto occlusion = CreateOcclusionTexture(texDesc, srvDesc, dsvDesc, "Skylighting::Occlusion");
		auto zenithOcclusion = CreateOcclusionTexture(texDesc, srvDesc, dsvDesc, "Skylighting::ZenithOcclusion");
		delete std::exchange(texOcclusion, occlusion.release());
		delete std::exchange(texZenithOcclusion, zenithOcclusion.release());
		zenithValid = false;
		zenithEyePending = false;
		needsOcclusionRefresh = true;
		resourceRebuildFailed.store(false, std::memory_order_release);
		if (!probeUpdateCompute)
			CompileComputeShaders();
	} catch (const std::exception&) {
		resourceRebuildFailed.store(true, std::memory_order_release);
		queuedResetSkylighting.store(true, std::memory_order_release);
	}
}

bool Skylighting::HasCurrentShadowData() const
{
	auto state = globals::state;
	auto renderer = globals::game::renderer;
	auto deferred = globals::deferred;
	auto shaderManager = globals::game::smState;
	if (!state || !renderer || !deferred || !shaderManager ||
		!state->HasDirectionalShadows() ||
		!deferred->directionalShadowLights || !deferred->directionalShadowLights->srv.get()) {
		return false;
	}

	auto shadowSceneNode = shaderManager->shadowSceneNode[0];
	if (!shadowSceneNode || !shadowSceneNode->GetRuntimeData().sunShadowDirLight)
		return false;

	auto& cascadeDepthStencil = renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kSHADOWMAPS_ESRAM];
	return IsTexture2DArraySRV(REX::W32::AsReal(cascadeDepthStencil.depthSRV), 2);
}

void Skylighting::ClearShaderCache()
{
	QueueResetSkylighting();
	probeUpdateCompute = nullptr;

	CompileComputeShaders();
}

void Skylighting::CompileComputeShaders()
{
	struct ShaderCompileInfo
	{
		winrt::com_ptr<ID3D11ComputeShader>* programPtr;
		std::string_view filename;
		std::vector<std::pair<const char*, const char*>> defines;
	};

	std::vector<ShaderCompileInfo>
		shaderInfos = {
			{ &probeUpdateCompute, "UpdateProbesCS.hlsl", {} },
		};
	if (REL::Module::IsVR())
		shaderInfos.front().defines.emplace_back("VR", nullptr);

	for (auto& info : shaderInfos) {
		auto path = std::filesystem::path("Data\\Shaders\\Skylighting") / info.filename;
		if (auto rawPtr = reinterpret_cast<ID3D11ComputeShader*>(Util::CompileShader(path.c_str(), info.defines, "cs_5_0")))
			info.programPtr->attach(rawPtr);
	}
}

float3 Skylighting::GetProbeCellSize() const
{
	const float fieldSize = ClampProbeFieldSize(settings.ProbeFieldSize);
	return { fieldSize / probeArrayDims[0], fieldSize / probeArrayDims[1], fieldSize * .5f / probeArrayDims[2] };
}

SkylightingReceiverCulling::Grid Skylighting::GetReceiverGrid(float3 cell, uint start, uint count) const
{
	for (float coordinate : { cell.x, cell.y, cell.z })
		if (!Util::IsFinite(coordinate) || std::abs(coordinate) > 1e7f)
			return {};
	if (!probeArrayDims[0] || !probeArrayDims[1] || !probeArrayDims[2])
		return {};
	const auto origin = cell * GetProbeCellSize();
	return {
		{ probeArrayDims[0], probeArrayDims[1], probeArrayDims[2] },
		{ WrapIndex(static_cast<int>(cell.x) - static_cast<int>(probeArrayDims[0] / 2), probeArrayDims[0]),
			WrapIndex(static_cast<int>(cell.y) - static_cast<int>(probeArrayDims[1] / 2), probeArrayDims[1]),
			WrapIndex(static_cast<int>(cell.z) - static_cast<int>(probeArrayDims[2] / 2), probeArrayDims[2]) },
		start, count, ClampProbeFieldSize(settings.ProbeFieldSize), { origin.x, origin.y, origin.z }
	};
}

float3 Skylighting::GetProbeCell(float3 a_eyePosition) const
{
	const auto cell = a_eyePosition / GetProbeCellSize();
	return { round(cell.x), round(cell.y), round(cell.z) };
}

std::optional<float> Skylighting::GetOcclusionCullBelowZ(const std::optional<float3>& worldEyePosition) const
{
	const auto* state = globals::state;
	if (!worldEyePosition || !worldProbeGrid || !state || !globals::game::shadowState ||
		HasPendingReset() || needsOcclusionRefresh || state->isMapMenuOpen ||
		state->frameCount - worldProbeGrid->frame > 1u ||
		!probeArrayDims[0] || !probeArrayDims[1] || !probeArrayDims[2])
		return std::nullopt;

	const auto& eyePosition = *worldEyePosition;
	if (!std::isfinite(eyePosition.x) || !std::isfinite(eyePosition.y) || !std::isfinite(eyePosition.z))
		return std::nullopt;

	const auto cellSize = GetProbeCellSize();
	const auto cellOrigin = GetProbeCell({ eyePosition.x, eyePosition.y, eyePosition.z }) * cellSize;
	const float bottomZ = cellOrigin.z - cellSize.z * probeArrayDims[2] * 0.5f;
	// World publication can follow capture; a changed height must keep every occluder.
	if (!std::isfinite(bottomZ) || bottomZ != worldProbeGrid->bottomZ)
		return std::nullopt;

	const float cutoff = bottomZ - kOcclusionBelowGridMargin;
	return std::isfinite(cutoff) ? std::optional<float>{ cutoff } : std::nullopt;
}

template <bool detailed>
bool Skylighting::PrepareOcclusionCapture(const std::optional<float3>& worldEyePosition, CSX::ProfilerRecording::SkylightingSchedule* detail)
{
	const auto* state = globals::state;
	if constexpr (detailed)
		if (detail)
			detail->decision = state ? "already_visited" : "state_unavailable";
	if (!state || lastOcclusionRenderFrame == state->frameCount || lastOcclusionScheduleFrame == state->frameCount)
		return false;

	if (!worldEyePosition || !std::isfinite(worldEyePosition->x) || !std::isfinite(worldEyePosition->y) || !std::isfinite(worldEyePosition->z)) {
		if constexpr (detailed)
			if (detail)
				detail->decision = "world_camera_unavailable";
		return false;
	}
	const auto cell = GetProbeCell(*worldEyePosition);
	const bool cellMoved = cell.x != prevCellID.x || cell.y != prevCellID.y || cell.z != prevCellID.z;
	const bool recovery = needsOcclusionRefresh || forcedFullUpdateFrames > 0 || cellMoved;
	if constexpr (detailed) {
		if (detail) {
			detail->conditionsAvailable = true;
			detail->cellMoved = cellMoved;
			detail->refreshRequested = needsOcclusionRefresh;
			detail->recoveryFrames = forcedFullUpdateFrames;
			detail->occlusionInterval = GetOcclusionUpdateInterval(settings);
			detail->probeInterval = GetProbeUpdateInterval(settings);
			detail->occlusionCadenceDue = IsUpdateDue(state->frameCount, lastOcclusionScheduleFrame, detail->occlusionInterval);
			detail->probeCadenceDue = IsUpdateDue(state->frameCount, lastProbeUpdateFrame, detail->probeInterval);
			detail->incremental = UsesIncrementalProbeSlices(settings, probeArrayDims[2]);
			detail->decision = "occlusion_cadence_not_due";
		}
	}
	if (!recovery && !IsUpdateDue(state->frameCount, lastOcclusionScheduleFrame, GetOcclusionUpdateInterval(settings)))
		return false;

	// Unconsumed sky captures must not slow the independent roof refresh cadence.
	lastOcclusionScheduleFrame = state->frameCount;
	occlusionScheduleCount = (occlusionScheduleCount + 1u) % kZenithCaptureInterval;
	zenithFrame = !needsOcclusionRefresh && occlusionScheduleCount == 0;
	if constexpr (detailed)
		if (detail)
			detail->decision = "probe_cadence_not_due";
	if (!recovery && !zenithFrame && !UsesIncrementalProbeSlices(settings, probeArrayDims[2]) &&
		!IsUpdateDue(state->frameCount, lastProbeUpdateFrame, GetProbeUpdateInterval(settings)))
		return false;

	occlusionCaptureCorner = nextOcclusionCorner;
	++frameCount;
	if constexpr (detailed) {
		if (detail) {
			detail->decision = "selected";
			detail->zenith = zenithFrame;
			detail->corner = occlusionCaptureCorner;
		}
	}
	return true;
}

bool Skylighting::HasProbeUpdateResources() const
{
	auto sky = globals::game::sky;
	return sky && sky->mode.get() == RE::Sky::Mode::kFull && globals::d3d::context &&
	       probeUpdateCompute.get() && comparisonSampler.get() &&
	       texOcclusion && texOcclusion->srv.get() &&
	       texZenithOcclusion && texZenithOcclusion->srv.get() && texZenithOcclusion->dsv.get() &&
	       texProbeArray && texProbeArray->srv.get() && texProbeArray->uav.get() &&
	       texAccumFramesArray && texAccumFramesArray->srv.get() && texAccumFramesArray->uav.get() &&
	       texShadowBitmask && texShadowBitmask->uav.get() &&
	       texShadowVisibility && texShadowVisibility->srv.get() && texShadowVisibility->uav.get();
}

Skylighting::SkylightingCB Skylighting::GetCommonBufferData(bool a_inWorld)
{
	probeUpdateBufferEnabled = false;
	auto data = Skylighting::SkylightingCB{};

	if (!a_inWorld || inOcclusion)
		return data;

	worldProbeGrid.reset();
	if (!IsRuntimeActive())
		return data;

	const bool shadowDataAvailable = HasCurrentShadowData();
	if (!shadowDataAvailable)
		shadowHistoryNeedsReset = true;

	if (UpdateInteriorState() || HasPendingReset() || needsOcclusionRefresh || !HasProbeUpdateResources())
		return data;

	if (globals::state->isMapMenuOpen)
		return data;

	auto eyePosNI = Util::GetEyePosition(0);
	auto eyePos = float3{ eyePosNI.x, eyePosNI.y, eyePosNI.z };
	if (!Util::IsFinite(eyePos.x) || !Util::IsFinite(eyePos.y) || !Util::IsFinite(eyePos.z))
		return data;
	// Capture projection uses the world camera published after precipitation rendering.
	if (zenithEyePending) {
		zenithEyePosition = eyePos;
		zenithValid = zenithCaptureFrame == globals::state->frameCount;
		zenithEyePending = false;
	}
	const float probeFieldSize = ClampProbeFieldSize(settings.ProbeFieldSize);

	const auto cellSize = GetProbeCellSize();
	const auto cellID = GetProbeCell(eyePos);
	auto cellOrigin = cellID * cellSize;
	const float bottomZ = cellOrigin.z - cellSize.z * probeArrayDims[2] * 0.5f;
	if (std::isfinite(cellOrigin.x) && std::isfinite(cellOrigin.y) && std::isfinite(bottomZ))
		worldProbeGrid = WorldProbeGrid{ bottomZ, globals::state->frameCount };
	float3 cellIDDiff = prevCellID - cellID;
	probeUpdateCellID = cellID;
	DirectX::XMINT3 cellIDDiffI = { (int)cellIDDiff.x, (int)cellIDDiff.y, (int)cellIDDiff.z };

	const uint sliceCount = settings.EnableIncrementalProbeUpdates ? ClampStableSliceCount(settings.StableSliceCount, probeArrayDims[2]) : 0u;
	if (activeSliceCount != sliceCount) {
		activeSliceCount = sliceCount;
		ResetProbeUpdateWindow(*this);
	}
	const bool cellMoved = cellIDDiffI.x != 0 || cellIDDiffI.y != 0 || cellIDDiffI.z != 0;
	if (cellMoved) {
		// Only a freshly cleared volume can accept a disjoint grid without another reset.
		if (std::abs(cellIDDiff.x) >= probeArrayDims[0] || std::abs(cellIDDiff.y) >= probeArrayDims[1] || std::abs(cellIDDiff.z) >= probeArrayDims[2]) {
			if (forcedFullUpdateFrames == 0 || lastProbeUpdateCapture) {
				QueueResetSkylighting();
				return data;
			}
			forcedFullUpdateFrames = kProbeHistoryWarmupUpdates;
		}
		ResetProbeUpdateWindow(*this);
	}
	const bool shouldForceFullUpdate = forcedFullUpdateFrames > 0 || cellMoved;
	forceProbeUpdateThisFrame = shouldForceFullUpdate;

	probeUpdateSliceStart = 0;
	probeUpdateSliceCount = probeArrayDims[2];

	if (UsesIncrementalProbeSlices(settings, probeArrayDims[2]) && !shouldForceFullUpdate) {
		probeUpdateSliceStart = probeUpdateSliceCursor;
		probeUpdateSliceCount = std::min(sliceCount, probeArrayDims[2] - probeUpdateSliceStart);
	}

	if (receiverCapture && receiverCapture->sequence == frameCount && lastProbeUpdateCapture != frameCount) {
		const auto grid = GetReceiverGrid(cellID, probeUpdateSliceStart, probeUpdateSliceCount);
		if (grid != receiverCapture->grid) {
			needsOcclusionRefresh = true;
			return data;
		}
		SkylightingReceiverCulling::Matrix projection;
		std::memcpy(projection.data(), &OcclusionTransform, sizeof(projection));
		if (!receiverCapture->footprint.MatchesProjection(projection, { eyePos.x, eyePos.y, eyePos.z }, grid.offset, receiverCapture->resolution)) {
			// A valid capture can expire when the world eye moves before buffer publication.
			if (!receiverCapture->footprint.MatchesProjection(projection, receiverCapture->worldEye, grid.offset, receiverCapture->resolution)) {
				receiverCullingUnsupported = true;
				needsOcclusionRefresh = true;
				logger::warn("Skylighting receiver culling disabled: capture and probe projections differ");
				return data;
			}
			// Retire only this capture; keep previous probes and the normal capture cadence.
			lastProbeUpdateCapture = frameCount;
		}
	}
	probeUpdateBufferEnabled = true;
	probeUpdateShadowDataAvailable = shadowDataAvailable;
	probeUpdateCapture = frameCount;
	return {
		.OcclusionViewProj = OcclusionTransform,
		.OcclusionSHBasis4Pi = occlusionSHBasis4Pi,
		.PosOffset = cellOrigin - eyePos,
		.ArrayOrigin = {
			WrapIndex(static_cast<int>(cellID.x) - static_cast<int>(probeArrayDims[0] / 2), probeArrayDims[0]),
			WrapIndex(static_cast<int>(cellID.y) - static_cast<int>(probeArrayDims[1] / 2), probeArrayDims[1]),
			WrapIndex(static_cast<int>(cellID.z) - static_cast<int>(probeArrayDims[2] / 2), probeArrayDims[2]) },
		.Enabled = 1u,
		.ValidMargin = { cellIDDiffI.x, cellIDDiffI.y, cellIDDiffI.z },
		.ArrayDims = { probeArrayDims[0], probeArrayDims[1], probeArrayDims[2] },
		.ProbeFieldSize = probeFieldSize,
		.MinDiffuseVisibility = settings.MinDiffuseVisibility,
		.MinSpecularVisibility = settings.MinSpecularVisibility,
		.ProbeUpdateSliceStart = probeUpdateSliceStart,
		.ProbeUpdateSliceCount = probeUpdateSliceCount,
		.ShadowDataAvailable = shadowDataAvailable ? 1u : 0u,
		.AccumulateOcclusion = zenithFrame ? 0u : 1u,
		.ZenithViewProj = zenithTransform,
		.ZenithOffset = eyePos - zenithEyePosition,
		.ZenithValid = zenithValid ? 1u : 0u
	};
}

void Skylighting::Prepass()
{
	auto context = globals::d3d::context;
	const bool shadowDataAvailable = HasCurrentShadowData();
	if (!shadowDataAvailable)
		shadowHistoryNeedsReset = true;
	// Captures and resource availability can change after world publication.
	if (context && probeUpdateBufferEnabled &&
		(shadowDataAvailable != probeUpdateShadowDataAvailable || probeUpdateCapture != frameCount))
		globals::state->UpdateFeatureData(true);
	if (!IsRuntimeActive() || UpdateInteriorState() || HasPendingReset() || needsOcclusionRefresh ||
		globals::state->isMapMenuOpen || !HasProbeUpdateResources() || !probeUpdateBufferEnabled) {
		// A loading event may invalidate history after the world buffer was uploaded.
		if (context && probeUpdateBufferEnabled)
			globals::state->UpdateFeatureData(true);
		if (context) {
			ID3D11ShaderResourceView* srv = nullptr;
			context->PSSetShaderResources(50, 1, &srv);
			context->PSSetShaderResources(51, 1, &srv);
			context->PSSetShaderResources(52, 1, &srv);
			context->PSSetShaderResources(53, 1, &srv);
		}
		return;
	}

	const bool updatingIncrementalSlices = UsesIncrementalProbeSlices(settings, probeArrayDims[2]) && probeUpdateSliceCount < probeArrayDims[2];
	const uint occlusionCornerBit = GetOcclusionCornerBit(occlusionCaptureCorner);
	const bool updateDue = updatingIncrementalSlices ? (probeUpdateCornerMask & occlusionCornerBit) == 0 :
	                                                   IsUpdateDue(globals::state->frameCount, lastProbeUpdateFrame, GetProbeUpdateInterval(settings));
	const bool freshCapture = lastOcclusionRenderFrame == globals::state->frameCount && lastProbeUpdateCapture != frameCount;
	const bool dispatchProbes = freshCapture && (forceProbeUpdateThisFrame || updateDue);
	const bool clearShadowHistory = shadowDataAvailable && shadowHistoryNeedsReset;
	if (dispatchProbes || clearShadowHistory) {
		// Probe volumes were exposed to pixel shaders by the previous frame.
		// Unbind them before writing the same resources through compute UAVs.
		std::array<ID3D11ShaderResourceView*, 2> nullPixelSRVs{};
		context->PSSetShaderResources(50, 1, nullPixelSRVs.data());
		context->PSSetShaderResources(51, 1, nullPixelSRVs.data());
		context->PSSetShaderResources(53, 1, nullPixelSRVs.data() + 1);

		// Recovery must clear every slice even when the probe dispatch is skipped.
		if (clearShadowHistory)
			ClearShadowHistory();

		if (dispatchProbes) {
			ID3D11ShaderResourceView* directionalShadowLightsSRV = nullptr;
			ID3D11ShaderResourceView* cascadeDepthSRV = nullptr;
			if (shadowDataAvailable) {
				directionalShadowLightsSRV = globals::deferred->directionalShadowLights->srv.get();
				auto& cascadeDepthStencil = globals::game::renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kSHADOWMAPS_ESRAM];
				cascadeDepthSRV = REX::W32::AsReal(cascadeDepthStencil.depthSRV);
			}

			std::array<ID3D11ShaderResourceView*, 5> srvs = {
				texOcclusion->srv.get(),
				nullptr,
				directionalShadowLightsSRV,
				cascadeDepthSRV,
				texZenithOcclusion->srv.get()
			};
			std::array<ID3D11UnorderedAccessView*, 4> uavs = {
				texProbeArray->uav.get(),
				texAccumFramesArray->uav.get(),
				texShadowBitmask->uav.get(),
				texShadowVisibility->uav.get()
			};
			std::array<ID3D11SamplerState*, 1> samplers = { comparisonSampler.get() };
			const SKSE::stl::scope_exit unbindCompute([&]() noexcept {
				srvs.fill(nullptr);
				uavs.fill(nullptr);
				samplers.fill(nullptr);
				context->CSSetSamplers(0, (uint)samplers.size(), samplers.data());
				context->CSSetShaderResources(0, (uint)srvs.size(), srvs.data());
				context->CSSetUnorderedAccessViews(0, (uint)uavs.size(), uavs.data(), nullptr);
				context->CSSetShader(nullptr, nullptr, 0);
			});

			// Update probe array
			{
				uint dispatchSliceCount = probeUpdateSliceCount == 0 ? 1 : probeUpdateSliceCount;
				if (dispatchSliceCount > probeArrayDims[2])
					dispatchSliceCount = probeArrayDims[2];

				context->CSSetSamplers(0, (uint)samplers.size(), samplers.data());
				context->CSSetShaderResources(0, (uint)srvs.size(), srvs.data());
				context->CSSetUnorderedAccessViews(0, (uint)uavs.size(), uavs.data(), nullptr);
				context->CSSetShader(probeUpdateCompute.get(), nullptr, 0);
				{
					CS_GPU_PASS("Skylighting::ProbeUpdate");
					context->Dispatch((probeArrayDims[0] + 7u) >> 3, (probeArrayDims[1] + 7u) >> 3, dispatchSliceCount);
				}
				// Buffer publication can repeat or outlive a skipped dispatch.
				lastProbeUpdateCapture = frameCount;
				lastProbeUpdateFrame = globals::state->frameCount;
				// A roof capture cannot retire the new border's pending sky initialization.
				if (!zenithFrame) {
					prevCellID = probeUpdateCellID;
					nextOcclusionCorner = (occlusionCaptureCorner + 1u) % kOcclusionCornerCount;
				}
				if (!zenithFrame && (forcedFullUpdateFrames > 0 || updatingIncrementalSlices)) {
					probeUpdateCornerMask |= occlusionCornerBit;

					// Recovery and slice progress require all four consumed quadrants.
					if ((probeUpdateCornerMask & kAllOcclusionCornersMask) == kAllOcclusionCornersMask) {
						if (forcedFullUpdateFrames > 0) {
							forcedFullUpdateFrames -= std::min(forcedFullUpdateFrames, kOcclusionCornerCount);
						} else {
							probeUpdateSliceCursor += probeUpdateSliceCount;
							if (probeUpdateSliceCursor >= probeArrayDims[2])
								probeUpdateSliceCursor = 0;
						}
						probeUpdateCornerMask = 0;
					}
				} else if (!zenithFrame) {
					ResetProbeUpdateWindow(*this);
				}
			}
		}
	}

	// Set PS shader resources
	{
		ID3D11ShaderResourceView* srv = texProbeArray->srv.get();
		context->PSSetShaderResources(50, 1, &srv);

		std::array<ID3D11ShaderResourceView*, 2> coverageSRVs = { texAccumFramesArray->srv.get(), texZenithOcclusion->srv.get() };
		context->PSSetShaderResources(51, (uint)coverageSRVs.size(), coverageSRVs.data());

		srv = texShadowVisibility->srv.get();
		context->PSSetShaderResources(53, 1, &srv);
	}
}

void Skylighting::PostPostLoad()
{
	logger::info("[SKYLIGHTING] Hooking BSLightingShaderProperty::GetPrecipitationOcclusionMapRenderPassesImp");
	using Property = BSLightingShaderProperty_GetPrecipitationOcclusionMapRenderPassesImpl;
	REL::Relocation<std::uintptr_t> propertyTable{ RE::VTABLE_BSLightingShaderProperty[0] };
	Property::func = propertyTable.write_vfunc(0x2D, &Property::thunk<false>);
	stl::write_thunk_call<Main_Precipitation_RenderOcclusion>(REL::RelocationID(35560, 36559).address() + REL::Relocate(0x3A1, 0x3A1, 0x2FA));

	if (REL::Module::IsVR())
		stl::write_thunk_call<SetViewFrustumVR>(REL::RelocationID(25643, 26185).address() + REL::Relocate(0x5D9, 0x59D, 0x5DC));
	else
		stl::write_thunk_call<SetViewFrustum>(REL::RelocationID(25643, 26185).address() + REL::Relocate(0x5D9, 0x59D, 0x5DC));

	MenuOpenCloseEventHandler::Register();
}

//////////////////////////////////////////////////////////////

struct RainEmitterProjectionCapture
{
	void* vftable_BSParticleShaderRainEmitter_0;
	char _pad_8[4056];
};

enum class ShaderTechnique
{
	// Sky
	SkySunOcclude = 0x2,

	// Grass
	GrassNoAlphaDirOnlyFlatLit = 0x3,
	GrassNoAlphaDirOnlyFlatLitSlope = 0x5,
	GrassNoAlphaDirOnlyVertLitSlope = 0x6,
	GrassNoAlphaDirOnlyFlatLitBillboard = 0x13,
	GrassNoAlphaDirOnlyFlatLitSlopeBillboard = 0x14,

	// Utility
	UtilityGeneralStart = 0x2B,

	// Effect
	EffectGeneralStart = 0x4000002C,

	// Lighting
	LightingGeneralStart = 0x4800002D,

	// DistantTree
	DistantTreeDistantTreeBlock = 0x5C00002E,
	DistantTreeDepth = 0x5C00002F,

	// Grass
	GrassDirOnlyFlatLit = 0x5C000030,
	GrassDirOnlyFlatLitSlope = 0x5C000032,
	GrassDirOnlyVertLitSlope = 0x5C000033,
	GrassDirOnlyFlatLitBillboard = 0x5C000040,
	GrassDirOnlyFlatLitSlopeBillboard = 0x5C000041,
	GrassRenderDepth = 0x5C00005C,

	// Sky
	SkySky = 0x5C00005E,
	SkyMoonAndStarsMask = 0x5C00005F,
	SkyStars = 0x5C000060,
	SkyTexture = 0x5C000061,
	SkyClouds = 0x5C000062,
	SkyCloudsLerp = 0x5C000063,
	SkyCloudsFade = 0x5C000064,

	// Particle
	ParticleParticles = 0x5C000065,
	ParticleParticlesGryColorAlpha = 0x5C000066,
	ParticleParticlesGryColor = 0x5C000067,
	ParticleParticlesGryAlpha = 0x5C000068,
	ParticleEnvCubeSnow = 0x5C000069,
	ParticleEnvCubeRain = 0x5C00006A,

	// Water
	WaterSimple = 0x5C00006B,
	WaterSimpleVc = 0x5C00006C,
	WaterStencil = 0x5C00006D,
	WaterStencilVc = 0x5C00006E,
	WaterDisplacementStencil = 0x5C00006F,
	WaterDisplacementStencilVc = 0x5C000070,
	WaterGeneralStart = 0x5C000071,

	// Sky
	SkySunGlare = 0x5C006072,

	// BloodSplater
	BloodSplaterFlare = 0x5C006073,
	BloodSplaterSplatter = 0x5C006074,
};

//////////////////////////////////////////////////////////////

template <bool detailed>
RE::BSShaderProperty::RenderPassArray* Skylighting::BSLightingShaderProperty_GetPrecipitationOcclusionMapRenderPassesImpl::thunk(
	RE::BSLightingShaderProperty* property,
	RE::BSGeometry* geometry,
	[[maybe_unused]] uint32_t renderMode,
	[[maybe_unused]] RE::BSGraphics::BSShaderAccumulator* accumulator)
{
	namespace Setup = CSX::ProfilerRecording::SkylightingSetupDetail;
	auto* detail = static_cast<Setup::Capture*>(nullptr);
	if constexpr (detailed)
		detail = &Setup::active->capture;
	auto& skylighting = globals::features::skylighting;

	if (!skylighting.IsRuntimeActive()) {
		skylighting.inOcclusion = false;
		return func(property, geometry, renderMode, accumulator);
	}

	using enum RE::BSShaderProperty::EShaderPropertyFlag;
	using enum RE::BSUtilityShader::Flags;
	auto* precipitationOcclusionMapRenderPassList = &property->occlusionPasses;
	{
		const Setup::Scope<detailed> timing(detail, Setup::Stage::PassListClear);
		auto batch = accumulator->GetRuntimeData().batchRenderer;
		batch->geometryGroups[14]->flags &= ~1;
		precipitationOcclusionMapRenderPassList->Clear();
	}
	{
		const Setup::Scope<detailed> timing(detail, Setup::Stage::GeometryFilter);
		if (skylighting.inOcclusion) {
			if (property->flags.any(kSkinned) && property->flags.none(kTreeAnim)) {
				Setup::Result<detailed>(detail, Setup::Outcome::Skinned);
				return precipitationOcclusionMapRenderPassList;
			}
		} else {
			if (property->flags.any(kSkinned)) {
				Setup::Result<detailed>(detail, Setup::Outcome::Skinned);
				return precipitationOcclusionMapRenderPassList;
			}
		}

		if (!(geometry->worldBound.radius > 32)) {
			Setup::Result<detailed>(detail, Setup::Outcome::SmallBound);
			return precipitationOcclusionMapRenderPassList;
		}

		const bool validOccluder = property->flags.any(kZBufferWrite) &&
		                           property->flags.none(kRefraction, kTempRefraction, kLODLandscape, kEyeReflect, kDecal, kDynamicDecal) &&
		                           (skylighting.inOcclusion || property->flags.none(kMultiTextureLandscape, kNoLODLandBlend));
		if (!validOccluder) {
			Setup::Result<detailed>(detail, Setup::Outcome::MaterialFlags);
			return precipitationOcclusionMapRenderPassList;
		}

		if (skylighting.inOcclusion) {
			const auto& bounds = geometry->worldBound;
			if (skylighting.receiverCapture && property->flags.none(kSkinned, kTreeAnim)) {
				if (skylighting.receiverCamera)
					skylighting.CompleteReceiverCulling();
				if (skylighting.receiverCapture &&
					!skylighting.receiverCapture->footprint.Retain({ { bounds.center.x, bounds.center.y, bounds.center.z }, bounds.radius })) {
					Setup::Result<detailed>(detail, Setup::Outcome::OutsideReceivers);
					return precipitationOcclusionMapRenderPassList;
				}
			}
			// Only complete, finite bounds can establish that no probe sees this occluder.
			if (skylighting.occlusionCullBelowZ &&
				std::isfinite(bounds.center.x) && std::isfinite(bounds.center.y) &&
				std::isfinite(bounds.center.z) && std::isfinite(bounds.radius) && bounds.radius > 0.0f &&
				static_cast<double>(bounds.center.z) + bounds.radius < *skylighting.occlusionCullBelowZ) {
				Setup::Result<detailed>(detail, Setup::Outcome::BelowGrid);
				return precipitationOcclusionMapRenderPassList;
			}

			if (auto userData = geometry->GetUserData()) {
				RE::BSFadeNode* fadeNode = nullptr;

				RE::NiNode* parent = geometry->parent;
				while (parent && !fadeNode) {
					fadeNode = parent->AsFadeNode();
					parent = parent->parent;
				}

				if (fadeNode) {
					static const RE::BSFixedString bsxKey{ "BSX" };
					if (auto extraData = fadeNode->GetExtraData(bsxKey)) {
						auto bsxFlags = (RE::BSXFlags*)extraData;
						auto value = static_cast<int32_t>(bsxFlags->value);

						int32_t excludedBSXFlags =
							static_cast<int32_t>(RE::BSXFlags::Flag::kRagdoll) |
							static_cast<int32_t>(RE::BSXFlags::Flag::kDynamic) |
							static_cast<int32_t>(RE::BSXFlags::Flag::kAddon) |
							static_cast<int32_t>(RE::BSXFlags::Flag::kNeedsTransformUpdate) |
							static_cast<int32_t>(RE::BSXFlags::Flag::kMagicShaderParticles) |
							static_cast<int32_t>(RE::BSXFlags::Flag::kLights) |
							static_cast<int32_t>(RE::BSXFlags::Flag::kBreakable) |
							static_cast<int32_t>(RE::BSXFlags::Flag::kSearchedBreakable);
						if (!skylighting.settings.IncludeMarkedRoofOccluders)
							excludedBSXFlags |= static_cast<int32_t>(RE::BSXFlags::Flag::kEditorMarker);

						if (value & excludedBSXFlags) {
							Setup::Result<detailed>(detail, Setup::Outcome::BsxFlags);
							return precipitationOcclusionMapRenderPassList;
						}
					}
				}
			}
		}

		Setup::Result<detailed>(detail, Setup::Outcome::Accepted);
	}
	{
		const Setup::Scope<detailed> timing(detail, Setup::Stage::PassConstruction);
		stl::enumeration<RE::BSUtilityShader::Flags> technique;
		technique.set(RenderDepth);

		if (property->flags.any(kVertexColors)) {
			technique.set(Vc);
		}

		const auto alphaProperty = static_cast<RE::NiAlphaProperty*>(geometry->GetGeometryRuntimeData().alphaProperty.get());
		if (alphaProperty && alphaProperty->GetAlphaTesting()) {
			technique.set(Texture);
			technique.set(AlphaTest);
		}

		if (property->flags.any(kLODObjects, kHDLODObjects)) {
			technique.set(LodObject);
		}

		if (property->flags.any(kTreeAnim)) {
			technique.set(TreeAnim);
		}

		precipitationOcclusionMapRenderPassList->EmplacePass(
			globals::game::utilityShader,
			property,
			geometry,
			technique.underlying() + static_cast<uint32_t>(ShaderTechnique::UtilityGeneralStart));
	}

	return precipitationOcclusionMapRenderPassList;
}

RE::BSShaderProperty::RenderPassArray* Skylighting::BSLightingShaderProperty_GetPrecipitationOcclusionMapRenderPassesImpl::DetailedThunk(
	RE::BSLightingShaderProperty* property, RE::BSGeometry* geometry, uint32_t renderMode, RE::BSGraphics::BSShaderAccumulator* accumulator)
{
	namespace Setup = CSX::ProfilerRecording::SkylightingSetupDetail;
	if (auto* context = Setup::Active(); context && context->accumulator == accumulator) {
		const Setup::PropertySampling sampling(context->capture, globals::features::skylighting.frameCount);
		return Setup::Measure<true>(&context->capture, Setup::Stage::PassBuilder, [&] { return thunk<true>(property, geometry, renderMode, accumulator); });
	}
	return thunk<false>(property, geometry, renderMode, accumulator);
}

void Skylighting::SetViewFrustum::thunk(RE::NiCamera* a_camera, RE::NiFrustum* a_frustum)
{
	auto& skylighting = globals::features::skylighting;

	if (skylighting.IsRuntimeActive() && skylighting.inOcclusion && !skylighting.zenithFrame) {
		ApplyOcclusionCornerFrustum(skylighting.occlusionCaptureCorner, *a_frustum);
	}

	func(a_camera, a_frustum);
}

void Skylighting::SetViewFrustumVR::thunk(RE::NiCamera* a_camera, RE::NiFrustum* a_frustum, uint a_eyeIndex)
{
	auto& skylighting = globals::features::skylighting;

	if (skylighting.IsRuntimeActive() && skylighting.inOcclusion && !skylighting.zenithFrame) {
		ApplyOcclusionCornerFrustum(skylighting.occlusionCaptureCorner, *a_frustum);
	}

	func(a_camera, a_frustum, a_eyeIndex);
}

float3 Skylighting::GetOcclusionDirection()
{
	float3 PrecipitationShaderDirectionF{ 0.0f, 0.0f, -1.0f };
	if (!zenithFrame) {
		float2 vPoint;
		constexpr float rcpRandMax = 1.f / RAND_MAX;
		static int randSeed = std::rand();
		static uint randFrameCount = 0;

		// r2 sequence
		vPoint = float2(randSeed * rcpRandMax) + (float)randFrameCount * float2(0.245122333753f, 0.430159709002f);
		vPoint.x -= static_cast<unsigned long long>(vPoint.x);
		vPoint.y -= static_cast<unsigned long long>(vPoint.y);

		randFrameCount++;
		if (randFrameCount == 1000) {
			randFrameCount = 0;
			randSeed = std::rand();
		}

		// disc transformation
		vPoint.x = sqrt(vPoint.x) * sin(settings.MaxZenith);
		vPoint.y *= 6.28318530718f;

		vPoint = { vPoint.x * cos(vPoint.y), vPoint.x * sin(vPoint.y) };
		PrecipitationShaderDirectionF = -float3{ vPoint.x, vPoint.y, sqrt(std::max(0.0f, 1.0f - vPoint.LengthSquared())) };
		PrecipitationShaderDirectionF.Normalize();
	}
	return PrecipitationShaderDirectionF;
}

void Skylighting::RenderOcclusion()
{
	if (CSX::ProfilerRecording::WorldDetail::IsActiveOnOwnerThread())
		RenderOcclusionImpl<true>();
	else
		RenderOcclusionImpl<false>();
}

void Skylighting::PrepareReceiverCulling(const std::optional<float3>& worldEyePosition, RE::NiCamera* camera)
{
	receiverCamera = nullptr;
	receiverCapture.reset();
	if (!settings.EnableReceiverCulling || receiverCullingUnsupported || zenithFrame || forcedFullUpdateFrames ||
		!camera || !texOcclusion || !UsesIncrementalProbeSlices(settings, probeArrayDims[2]) ||
		!GetOcclusionCullBelowZ(worldEyePosition) || activeSliceCount != ClampStableSliceCount(settings.StableSliceCount, probeArrayDims[2]) ||
		probeUpdateSliceCursor >= probeArrayDims[2])
		return;
	const auto cell = GetProbeCell(*worldEyePosition);
	if (cell.x != prevCellID.x || cell.y != prevCellID.y || cell.z != prevCellID.z)
		return;

	D3D11_TEXTURE2D_DESC texture{};
	texOcclusion->resource->GetDesc(&texture);
	if (texture.SampleDesc.Count != 1)
		return;
	const auto grid = GetReceiverGrid(cell, probeUpdateSliceCursor, std::min(activeSliceCount, probeArrayDims[2] - probeUpdateSliceCursor));
	const auto resolution = std::min(texture.Width, texture.Height);
	if (!grid.count || !resolution)
		return;
	receiverCapture = SkylightingReceiverCulling::Capture{ grid, {}, frameCount, resolution,
		{ worldEyePosition->x, worldEyePosition->y, worldEyePosition->z } };
	receiverCamera = camera;
}

void Skylighting::CompleteReceiverCulling()
{
	auto* camera = std::exchange(receiverCamera, nullptr);
	if (!camera || !receiverCapture)
		return;
	const auto& capture = *receiverCapture;
	float3 receiverOffset{};
	if (globals::game::isVR) {
		auto* worldScene = RE::Main::WorldRootNode();
		auto* worldCamera = worldScene ? worldScene->BSSceneGraph::GetRuntimeData().camera.get() : nullptr;
		if (!worldCamera) {
			receiverCapture.reset();
			return;
		}
		// RenderMask uses the world camera; renderer eye origins can belong to another pass.
		const auto& origin = worldCamera->world.translate;
		receiverOffset = { origin.x - capture.worldEye[0], origin.y - capture.worldEye[1], origin.z - capture.worldEye[2] };
	}

	// SetupMask updates this camera again before visiting geometry.
	SkylightingReceiverCulling::Matrix projection;
	const auto& native = globals::game::isVR ? camera->GetVRRuntimeData().worldToCam : camera->GetRuntimeData().worldToCam;
	std::memcpy(projection.data(), native, sizeof(projection));
	const auto& frustum = camera->GetRuntimeData2().viewFrustum;
	const auto footprint = SkylightingReceiverCulling::Footprint::FromCamera(capture.grid, projection,
		{ frustum.fLeft, frustum.fRight, frustum.fTop, frustum.fBottom }, frustum.bOrtho, capture.resolution,
		{ receiverOffset.x, receiverOffset.y, receiverOffset.z });
	if (footprint.IsSelective())
		receiverCapture->footprint = footprint;
	else
		receiverCapture.reset();
}

void Skylighting::EndReceiverCollection()
{
	if (std::exchange(receiverCamera, nullptr))
		receiverCapture.reset();
}

template <bool detailed>
__declspec(noinline) void Skylighting::RenderOcclusionImpl()
{
	ZoneScopedS(8);

	if (!IsRuntimeActive()) {
		inOcclusion = false;
		Main_Precipitation_RenderOcclusion::func();
		return;
	}

	auto shaderCache = globals::shaderCache;
	auto renderer = globals::game::renderer;
	auto sky = globals::game::sky;
	auto precip = sky ? sky->precip : nullptr;

	if (!precip)
		return;

	if (UpdateInteriorState())
		return;

	if (!shaderCache->IsEnabled()) {
		CS_GPU_PASS("Skylighting::PrecipitationMask");
		Main_Precipitation_RenderOcclusion::func();
		return;
	}

	// Preserve the probe eye before precipitation switches the renderer camera.
	std::optional<float3> worldEyePosition;
	if (globals::game::shadowState) {
		const auto eyePosition = Util::GetEyePosition(0);
		worldEyePosition = float3{ eyePosition.x, eyePosition.y, eyePosition.z };
	}
	const auto cullBelowZ = GetOcclusionCullBelowZ(worldEyePosition);

	{
		CS_GPU_PASS("Skylighting::PrecipitationMask");

		if (auto precipObject = GetActivePrecipitationObject(precip)) {
			precip->SetupMask();
			if (auto* rain = GetRainEmitter(precipObject))
				precip->RenderMask(rain);
		}
	}

	auto occlusionCamera = precip->occlusionData.camera;
	if (!occlusionCamera || !renderer ||
		!texZenithOcclusion || !texZenithOcclusion->resource.get() || !texZenithOcclusion->srv.get() || !texZenithOcclusion->dsv.get() ||
		!texOcclusion || !texOcclusion->resource.get() || !texOcclusion->srv.get() || !texOcclusion->dsv.get())
		return;

	{
		namespace Detail = CSX::ProfilerRecording::SkylightingDetail;
		Detail::CaptureHandle<detailed> detail = nullptr;
		if constexpr (detailed)
			if (globals::state)
				detail = Detail::Begin(globals::state->frameCount);
		const Detail::Completion<detailed> finishDetail(detail);
		CS_GPU_PASS_CAPTURE("Skylighting::SkylightingMask", Detail::Existing<detailed>(detail, Detail::Total));

		if (HasPendingReset())
			Detail::Run<Detail::Reset, detailed>(detail, [&] { EarlyPrepass(); });
		if (HasPendingReset()) {
			if constexpr (detailed)
				if (detail)
					detail->schedule.decision = "reset_pending";
			return;
		}

		CSX::ProfilerRecording::SkylightingSchedule* schedule = nullptr;
		if constexpr (detailed)
			if (detail)
				schedule = &detail->schedule;
		if (!PrepareOcclusionCapture<detailed>(worldEyePosition, schedule))
			return;

		auto& precipitation = renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kPRECIPITATION_OCCLUSION_MAP];
		const RE::BSGraphics::DepthStencilData precipitationCopy = precipitation;

		static float& PrecipitationShaderCubeSize = (*(float*)REL::RelocationID(515451, 401590).address());
		const float originalPrecipitationShaderCubeSize = PrecipitationShaderCubeSize;

		static RE::NiPoint3& PrecipitationShaderDirection = (*(RE::NiPoint3*)REL::RelocationID(515509, 401648).address());
		const RE::NiPoint3 originalParticleShaderDirection = PrecipitationShaderDirection;
		static REL::Relocation<void(RE::Precipitation*, RE::NiPointer<RE::NiCamera>)> _computeProjection{ REL::RelocationID(25643, 26185) };
		const float originaLastCubeSize = precip->lastCubeSize;
		const bool originalOcclusionState = inOcclusion;
		const auto originalCullBelowZ = occlusionCullBelowZ;
		bool projectionChanged = false;

		const SKSE::stl::scope_exit restoreEngineState([&]() noexcept {
			Detail::Run<Detail::Restoration, detailed>(detail, [&] {
				inOcclusion = originalOcclusionState;
				occlusionCullBelowZ = originalCullBelowZ;
				PrecipitationShaderCubeSize = originalPrecipitationShaderCubeSize;
				precip->lastCubeSize = originaLastCubeSize;
				PrecipitationShaderDirection = originalParticleShaderDirection;
				precipitation = precipitationCopy;
				if (projectionChanged) {
					ZoneScopedN("Skylighting - Restore Projection");
					_computeProjection(precip, occlusionCamera);
				}
			});
		});

		auto* captureTarget = zenithFrame ? texZenithOcclusion : texOcclusion;
		if (zenithFrame) {
			ID3D11ShaderResourceView* nullSRV = nullptr;
			globals::d3d::context->PSSetShaderResources(52, 1, &nullSRV);
		}
		precipitation.depthSRV = REX::W32::AsW32(captureTarget->srv.get());
		precipitation.texture = REX::W32::AsW32(captureTarget->resource.get());
		precipitation.views[0] = REX::W32::AsW32(captureTarget->dsv.get());

		inOcclusion = true;
		occlusionCullBelowZ = worldProbeGrid ? cullBelowZ : std::nullopt;
		PrecipitationShaderCubeSize = zenithFrame ? kZenithOcclusionExtent : ClampProbeFieldSize(settings.ProbeFieldSize);
		precip->lastCubeSize = PrecipitationShaderCubeSize;

		const auto PrecipitationShaderDirectionF = GetOcclusionDirection();

		PrecipitationShaderDirection = { PrecipitationShaderDirectionF.x, PrecipitationShaderDirectionF.y, PrecipitationShaderDirectionF.z };

		{
			ZoneScopedN("Skylighting - Setup Projection");
			projectionChanged = true;
			Detail::Run<Detail::ProjectionSetup, detailed>(detail, [&] { _computeProjection(precip, occlusionCamera); });
			PrepareReceiverCulling(worldEyePosition, occlusionCamera.get());
			const SKSE::stl::scope_exit finishCollection([&]() noexcept { EndReceiverCollection(); });
			if constexpr (detailed)
				Detail::RunMaskSetup(detail, precip);
			else
				precip->SetupMask();
		}

		RainEmitterProjectionCapture rainCapture{};
		{
			CS_GPU_PASS_CAPTURE("Skylighting::OcclusionMask", Detail::Existing<detailed>(detail, Detail::MaskRender));
			const auto renderMask = [&] { precip->RenderMask(reinterpret_cast<RE::BSParticleShaderRainEmitter*>(&rainCapture)); };
			if constexpr (detailed) {
				const Profiler::ScopedDrawObserver observe(globals::profiler, detail.get());
				renderMask();
			} else {
				renderMask();
			}
		}
		const auto& projection = reinterpret_cast<RE::BSParticleShaderRainEmitter*>(&rainCapture)->occlusionProjection;
		if (zenithFrame) {
			zenithTransform = projection;
			zenithCaptureFrame = globals::state->frameCount;
			zenithValid = false;
			zenithEyePending = true;
		} else {
			OcclusionDir = -float4{ PrecipitationShaderDirectionF.x, PrecipitationShaderDirectionF.y, PrecipitationShaderDirectionF.z, 0 };
			occlusionSHBasis4Pi = EvaluateDirectionalSHBasis4Pi(float3{ OcclusionDir.x, OcclusionDir.y, OcclusionDir.z });
			needsOcclusionRefresh = false;
			OcclusionTransform = projection;
		}
		lastOcclusionRenderFrame = globals::state->frameCount;
		if constexpr (detailed)
			if (detail)
				detail->completed = true;
	}
}

void Skylighting::Main_Precipitation_RenderOcclusion::thunk()
{
	globals::features::skylighting.RenderOcclusion();
}

RE::BSEventNotifyControl Skylighting::MenuOpenCloseEventHandler::ProcessEvent(const RE::MenuOpenCloseEvent* a_event, RE::BSTEventSource<RE::MenuOpenCloseEvent>*)
{
	if (a_event && a_event->menuName == RE::LoadingMenu::MENU_NAME && !a_event->opening)
		globals::features::skylighting.QueueResetSkylighting();

	return RE::BSEventNotifyControl::kContinue;
}
