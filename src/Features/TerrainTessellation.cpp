#include "TerrainTessellation.h"

#include "Globals.h"
#include "GpuPass.h"
#include "Profiler.h"
#include "ShaderCache.h"
#include "State.h"
#include "TerrainBlending.h"
#include "TerrainTessellation/TerrainTessellationBorders.h"
#include "TerrainTessellation/TerrainTessellationCache.h"
#include "TerrainTessellation/TerrainTessellationCullingPolicy.h"
#include "TerrainTessellation/TerrainTessellationDecalPatches.h"
#include "TerrainTessellation/TerrainTessellationDecals.h"
#include "TerrainTessellation/TerrainTessellationDrawState.h"
#include "TerrainTessellation/TerrainTessellationMaterial.h"
#include "TerrainTessellation/TerrainTessellationMaterialPolicy.h"
#include "TerrainTessellation/TerrainTessellationPipelines.h"
#include "Upscaling.h"
#include "Utils/D3D.h"
#include "Utils/Finite.h"
#include "Utils/Game.h"

#include <cmath>
#include <cstring>
#include <unordered_map>

namespace
{
	struct alignas(16) DrawConstants
	{
		float4 worldOrigin;
		float4 playerRange;
		float4 previousPlayerRange;
		float4 quality;
		float4 surface;
		float4 previousSurface;
		float4 quadBounds;
		float4 eyePosition;
		float4 shape;
		float4 previousShape;
		float4 material;
		float4 previousMaterial;
		float4 materialBlend;
		float4 previousQuadBounds;
	};
	static_assert(sizeof(DrawConstants) == 224);

	void ApplyShadowDetail(DrawConstants& constants, uint32_t maximum)
	{
		if (maximum == 0)
			return;
		// Displacement samples must agree across passes even when their subdivision limits differ.
		const float limit = float(maximum);
		constants.quality.x = std::min(constants.quality.x, limit);
		constants.quality.y = std::min(constants.quality.y, limit);
		constants.material.y = std::min(constants.material.y, limit);
	}

	bool SurfaceLightingChanged(const DrawConstants& frame)
	{
		if (frame.shape.w != frame.previousShape.w)
			return true;
		if (frame.shape.w == 0)
			return false;
		const bool broad = frame.shape.y > 0 && frame.shape.z > 0;
		const bool previousBroad = frame.previousShape.y > 0 && frame.previousShape.z > 0;
		return frame.shape.x != frame.previousShape.x || broad != previousBroad ||
		       (broad && (frame.shape.y != frame.previousShape.y || frame.shape.z != frame.previousShape.z)) ||
		       frame.surface.x != frame.previousSurface.x || frame.surface.y != frame.previousSurface.y ||
		       frame.playerRange.w != frame.previousPlayerRange.w ||
		       (frame.playerRange.w > 0 && frame.surface.z != frame.previousSurface.z);
	}

	bool FinitePosition(const RE::NiPoint3& position)
	{
		return Util::IsFinite(position.x) && Util::IsFinite(position.y) && Util::IsFinite(position.z);
	}

	bool InRange(const TerrainTessellationCache::Quad& quad, const float4& playerRange)
	{
		return TerrainTessellationSurface::RangeIntersects(
			{ quad.modelMinimum.x, quad.modelMinimum.y, quad.modelMaximum.x, quad.modelMaximum.y },
			playerRange.x - quad.worldOrigin.x, playerRange.y - quad.worldOrigin.y, playerRange.w);
	}

	struct Volume
	{
		TerrainTessellationCulling::Point center, extent;
	};
	Volume QuadVolume(const TerrainTessellationCache::Quad& quad)
	{
		const TerrainTessellationCulling::Point center{
			quad.worldOrigin.x + (quad.modelMinimum.x + quad.modelMaximum.x) * .5f,
			quad.worldOrigin.y + (quad.modelMinimum.y + quad.modelMaximum.y) * .5f,
			quad.worldOrigin.z + (quad.heightBounds.minimum + quad.heightBounds.maximum) * .5f
		};
		const TerrainTessellationCulling::Point extent{
			(quad.modelMaximum.x - quad.modelMinimum.x) * .5f,
			(quad.modelMaximum.y - quad.modelMinimum.y) * .5f,
			(quad.heightBounds.maximum - quad.heightBounds.minimum) * .5f
		};
		return { center, extent };
	}

	std::string_view ResourceFailure(const TerrainTessellationCache::Status& cache, const TerrainTessellationDecals::Status& decals)
	{
		if (cache.deviceRemoved)
			return "The graphics device was removed. Terrain Tessellation requires a game restart.";
		if (cache.failed)
			return "Terrain cache resources are unavailable. Check CSX.log for the failure.";
		if (decals.failed || !decals.installed)
			return "Terrain decal protection is unavailable. Native terrain is retained; check CSX.log.";
		return {};
	}
}

struct TerrainTessellation::Runtime
{
	struct Admission
	{
		std::shared_ptr<const TerrainTessellationCache::Quad> quad;
		uint64_t frame = 0;
		bool decalProtected = false;
		bool previousSmoothed = false;
		bool smoothed = false;
		uint64_t cullView = 0;
		bool automaticCull = false;
		uint32_t cullInstances = 0;
		uint32_t cullLimit = 0;
		TerrainTessellationDecals::Footprints footprints, previousFootprints;
		std::shared_ptr<TerrainTessellationMaterial::Surface> material;
		bool previousMaterial = false, materialApplied = false;
		bool materialSelected = false, materialFullDetail = false;
		uint32_t materialFactor = TerrainTessellationPolicy::MinimumMaterialFactor;
		TerrainTessellationMaterialWork::Passes materialPasses;
		bool nativeFallback = false;
		bool sharedBorders = false, previousSharedBorders = false;
	};
	TerrainTessellationCache cache;
	TerrainTessellationBorders borders;
	TerrainTessellationDecalPatches decals;
	TerrainTessellationPipelines pipelines;
	TerrainTessellationMaterial materials;
	TerrainTessellationMaterial::Frame materialFrame;
	ID3D11Device* setupDevice = nullptr;
	ID3D11DeviceContext* setupContext = nullptr;
	winrt::com_ptr<ID3D11DeviceContext1> context;
	winrt::com_ptr<ID3D11Buffer> constants;
	winrt::com_ptr<ID3D11Buffer> decalConstants;
	TerrainTessellationDecalPatches::Draw* decal = nullptr;
	std::atomic_bool decalRetryAvailable{ false };
	uint32_t decalMode = TerrainTessellationDecals::ProtectChunk;
	bool automaticCulling = true;
	uint32_t shadowMaxFactor = 0;
	bool reusePatchSurface = false;
	TerrainTessellationCulling::Source cullSource;
	TerrainTessellationCulling::View cullView;
	uint64_t cullViewGeneration = 0;
	std::shared_ptr<const TerrainTessellationCache::Quad> quad;
	Admission* admission = nullptr;
	RE::BSShader* shader = nullptr;
	DrawConstants frame{};
	std::unordered_map<RE::BSGeometry*, Admission> admissions;
	uint64_t frameIndex = 0;
	bool frameEnabled = false, previousEnabled = false, drawing = false, historyReset = false;
	uint64_t defineGeneration = 0;
	uint32_t preparationConfiguration = 0;
	std::atomic_bool asyncPreparation{ false };
	std::atomic_bool failed{ false }, clearShaders{ false }, retireResources{ false }, ready{ false }, stagesRequired{ false }, warming{ false };
	std::atomic_bool retryPending{ false }, restartRequired{ false };
#ifdef DEVBENCH_BRIDGE_ENABLED
	std::atomic_uint64_t drawCount{ 0 }, fallbackCount{ 0 }, pipelineCount{ 0 };
	TerrainTessellationDecals::Diagnostics decalDiagnostics, publishedDecalDiagnostics;
	uint32_t publishedSharedCells = 0;
	std::array<std::atomic_uint64_t, TerrainTessellationMaterial::ReasonNames.size()> materialSnapshots{};
	Settings published;
#endif
	mutable std::mutex statusMutex;
	std::string failure;
	void RefreshCullView();
	bool UsesAutomaticMaterialDetail() const noexcept;
	float MaterialCoverage(const Admission& candidate);
	bool SelectMaterialDetail(const Admission& candidate, const TerrainTessellationMaterialWork::Passes& previousPasses, bool retained);
	DrawConstants DetailConstants(const Admission& candidate, uint32_t subdivisionLimit = 0) const;
	uint32_t SelectCullingMode(bool matchingView, uint32_t instances, uint32_t subdivisionLimit = 0);
	bool RecordDraw(uint32_t instances);
};

bool TerrainTessellation::Runtime::UsesAutomaticMaterialDetail() const noexcept
{
	return materialFrame.mode != 0 && materialFrame.strength > 0 && materialFrame.automatic &&
	       materialFrame.factor > TerrainTessellationPolicy::MinimumMaterialFactor;
}

bool TerrainTessellation::Runtime::RecordDraw(uint32_t instances)
{
	const bool materialWork = !decal && admission->materialSelected && UsesAutomaticMaterialDetail();
	const bool shadow = (shadowMaxFactor || materialWork) && TerrainTessellationPipelines::IsShadowMap(*shader, globals::state->currentVertexDescriptor);
	if (materialWork)
		admission->materialPasses.Record(shadow, instances);
	return shadow;
}

void TerrainTessellation::Runtime::RefreshCullView()
{
	auto& data = *this;
	TerrainTessellationCulling::Source source;
	source.eyes = globals::game::isVR ? 2u : 1u;
	for (uint32_t eye = 0; eye < source.eyes; ++eye) {
		std::memcpy(source.projection[eye].data(), &globals::game::frameBufferCached.GetCameraViewProj(eye), sizeof(source.projection[eye]));
		const auto& origin = globals::game::frameBufferCached.GetCameraPosAdjust(eye);
		source.cameraOrigin[eye] = { origin.x, origin.y, origin.z };
		if (data.UsesAutomaticMaterialDetail()) {
			const auto& view = globals::game::frameBufferCached.GetCameraView(eye);
			std::memcpy(source.depth[eye].data(), reinterpret_cast<const std::byte*>(&view) + 8 * sizeof(float), sizeof(source.depth[eye]));
		}
	}
	if (!data.cullViewGeneration || source != data.cullSource) {
		data.cullSource = source;
		data.cullView = TerrainTessellationCulling::Prepare(source);
		++data.cullViewGeneration;
	}
}

float TerrainTessellation::Runtime::MaterialCoverage(const Admission& candidate)
{
	if (candidate.footprints.count != 0 || (materialFrame.mode == 1 && frame.playerRange.w > 0 && frame.surface.z >= 1))
		return 0;
	RefreshCullView();
	const auto [center, extent] = QuadVolume(*candidate.quad);
	const auto dimensions = Util::ConvertToDynamic(globals::state->screenSize);
	return TerrainTessellationMaterialPolicy::PixelCoverage(cullSource, cullView, center, extent, dimensions.x, dimensions.y,
		{ frame.playerRange.x, frame.playerRange.y, frame.playerRange.z }, frame.playerRange.w * (1 - frame.surface.z), materialFrame.mode == 2);
}

bool TerrainTessellation::Runtime::SelectMaterialDetail(const Admission& candidate, const TerrainTessellationMaterialWork::Passes& previousPasses, bool retained)
{
	if (!UsesAutomaticMaterialDetail())
		return true;
	const float coverage = MaterialCoverage(candidate);
	if (coverage <= 0)
		return false;
	const auto& terrain = *candidate.quad;
	const auto& surface = *candidate.material;
	TerrainTessellationMaterialWork::Detail detail;
	detail.origin = { terrain.worldOrigin.x, terrain.worldOrigin.y, terrain.worldOrigin.z };
	detail.eye = { frame.eyePosition.x, frame.eyePosition.y, frame.eyePosition.z };
	detail.bounds = { terrain.modelMinimum.x, terrain.modelMinimum.y, terrain.modelMaximum.x, terrain.modelMaximum.y };
	detail.playerRange = { frame.playerRange.x, frame.playerRange.y, frame.playerRange.z, frame.playerRange.w };
	detail.previousPlayerRange = candidate.previousMaterial ?
	                                 TerrainTessellationMaterialWork::Vector{ frame.previousPlayerRange.x, frame.previousPlayerRange.y, frame.previousPlayerRange.z, frame.previousPlayerRange.w } :
	                                 detail.playerRange;
	detail.fade = frame.surface.z;
	detail.previousFade = candidate.previousMaterial ? frame.previousSurface.z : detail.fade;
	detail.pixelScale = std::max(frame.surface.w, frame.previousSurface.w);
	detail.errorPixels = frame.quality.z;
	detail.materialMaximum = materialFrame.factor;
	detail.shadowMaximum = shadowMaxFactor;
	if (frame.surface.x > 0 || (candidate.previousSmoothed && frame.previousSurface.x > 0))
		detail.smoothingMaximum = uint32_t(frame.quality.w == 0 ? frame.quality.x : frame.quality.y);
	const float strength = std::max(materialFrame.strength, candidate.previousMaterial ? frame.previousMaterial.z : 0.0f);
	for (size_t layer = 0; layer < detail.potential.size(); ++layer)
		detail.potential[layer] = std::min(surface.parameters.layers[layer][0] * .05f * surface.parameters.geometry[0] * strength, surface.parameters.geometry[3]);
	const auto vertices = TerrainTessellationMaterialWork::Estimate(surface.detailRegions, detail);
	return TerrainTessellationMaterialPolicy::Worthwhile(coverage, surface.activeLayers, vertices, previousPasses,
		cullView.eyes, materialFrame.variation, materialFrame.mode == 2, retained);
}

DrawConstants TerrainTessellation::Runtime::DetailConstants(const Admission& candidate, uint32_t subdivisionLimit) const
{
	auto detail = frame;
	detail.material.y = float(candidate.materialFactor);
	ApplyShadowDetail(detail, subdivisionLimit);
	// Visibility can change density, but all passes retain the same displaced height function.
	detail.materialBlend = { candidate.materialSelected ? 1.0f : 0.0f, candidate.previousMaterial ? 1.0f : 0.0f, 0, candidate.sharedBorders ? 1.0f : 0.0f };
	if (!candidate.materialSelected)
		detail.material = {};
	if (!candidate.materialSelected || !candidate.previousMaterial)
		detail.previousMaterial = {};
	return detail;
}

uint32_t TerrainTessellation::Runtime::SelectCullingMode(bool matchingView, uint32_t instances, uint32_t subdivisionLimit)
{
	auto& data = *this;
	uint32_t cullingMode = data.frame.worldOrigin.w == 0 ? 0 : (data.frame.worldOrigin.w > 1 ? 2 : 1);
	if (cullingMode && data.automaticCulling && !data.decal) {
		if (!matchingView)
			return 0;
		data.RefreshCullView();
		if (data.admission->cullView != data.cullViewGeneration || data.admission->cullInstances != instances || data.admission->cullLimit != subdivisionLimit) {
			const auto& terrainQuad = *data.quad;
			const auto [center, extent] = QuadVolume(terrainQuad);
			const float farX = std::abs(center[0] - data.frame.playerRange.x) + extent[0];
			const float farY = std::abs(center[1] - data.frame.playerRange.y) + extent[1];
			const bool entireRange = data.frame.playerRange.w == 0 || farX * farX + farY * farY < data.frame.playerRange.w * data.frame.playerRange.w;
			const auto detail = data.DetailConstants(*data.admission, subdivisionLimit);
			const auto materialMaximum = data.admission->materialSelected ? uint32_t(detail.material.y) : 1u;
			const bool smoothing = data.frame.surface.x > 0 || (data.admission->previousSmoothed && data.frame.previousSurface.x > 0);
			const float threshold = TerrainTessellationCulling::MinimumHiddenFraction(data.frame.quality.w == 0,
				uint32_t(detail.quality.x), entireRange, materialMaximum, smoothing);
			data.admission->automaticCull = TerrainTessellationCulling::HiddenFraction(data.cullView, center, extent, cullingMode == 2 && instances > 1) >= threshold;
			data.admission->cullView = data.cullViewGeneration;
			data.admission->cullInstances = instances;
			data.admission->cullLimit = subdivisionLimit;
		}
		if (!data.admission->automaticCull)
			cullingMode = 0;
	}
	return cullingMode;
}

struct TerrainTessellation::Hooks
{
	template <bool Utility>
	struct SetupGeometry
	{
		static void thunk(RE::BSShader* shader, RE::BSRenderPass* pass, uint32_t flags)
		{
			func(shader, pass, flags);
			globals::features::terrainTessellation.BeginPass(shader, pass);
		}
		static inline decltype(&thunk) func = nullptr;
	};
	template <bool Utility>
	struct RestoreGeometry
	{
		static void thunk(RE::BSShader* shader, RE::BSRenderPass* pass, uint32_t flags)
		{
			globals::features::terrainTessellation.EndPass();
			func(shader, pass, flags);
		}
		static inline decltype(&thunk) func = nullptr;
	};
	struct DrawIndexed
	{
		static void thunk(ID3D11DeviceContext* context, UINT count, UINT start, INT base)
		{
			auto& feature = globals::features::terrainTessellation;
			if (context != globals::d3d::context || !feature.HasActivePass() || !feature.Draw(count, 1, start, base, 0))
				func(context, count, start, base);
		}
		static inline decltype(&thunk) func = nullptr;
	};
	struct DrawIndexedInstanced
	{
		static void thunk(ID3D11DeviceContext* context, UINT count, UINT instances, UINT start, INT base, UINT firstInstance)
		{
			auto& feature = globals::features::terrainTessellation;
			if (context != globals::d3d::context || !feature.HasActivePass() || !feature.Draw(count, instances, start, base, firstInstance))
				func(context, count, instances, start, base, firstInstance);
		}
		static inline decltype(&thunk) func = nullptr;
	};
};

TerrainTessellation::TerrainTessellation() : runtime(std::make_unique<Runtime>()) {}
TerrainTessellation::~TerrainTessellation() = default;

TerrainTessellation::Settings TerrainTessellation::GetSettings() const
{
	const std::lock_guard lock(settingsMutex);
	return requested;
}

void TerrainTessellation::SetSettings(const Settings& settings)
{
	TerrainTessellationPolicy::Validate(settings);
	const std::lock_guard lock(settingsMutex);
	requested = settings;
	requestedEnabled.store(settings.Enabled, std::memory_order_release);
	settingsPending.store(true, std::memory_order_release);
}

void TerrainTessellation::SetPerformanceCostMeasurementEnabled(bool enabled)
{
	ApplySettingsPatch({ { "Enabled", enabled } });
}

void TerrainTessellation::ApplySettingsPatch(const json& patch)
{
	const std::lock_guard lock(settingsMutex);
	requested = TerrainTessellationPolicy::Parse(patch, requested);
	requestedEnabled.store(requested.Enabled, std::memory_order_release);
	settingsPending.store(true, std::memory_order_release);
}

void TerrainTessellation::RestorePerformanceToggleState(const json& saved)
{
	SetSettings(TerrainTessellationPolicy::Parse(saved));
}

void TerrainTessellation::Fail(std::string_view reason, bool requiresRestart) noexcept
{
	auto& data = *runtime;
	const bool escalated = requiresRestart && !data.restartRequired.exchange(true, std::memory_order_acq_rel);
	const bool firstFailure = !data.failed.exchange(true, std::memory_order_acq_rel);
	data.retryPending.store(false, std::memory_order_release);
	if (data.frameEnabled)
		ResetTemporalHistory();
	data.frameEnabled = false;
	data.stagesRequired.store(false, std::memory_order_release);
	data.clearShaders.store(true, std::memory_order_release);
	activePass.store(false, std::memory_order_release);
	if (!firstFailure && !escalated)
		return;
#ifdef DEVBENCH_BRIDGE_ENABLED
	data.fallbackCount.fetch_add(1, std::memory_order_relaxed);
#endif
	try {
		const std::lock_guard lock(data.statusMutex);
		data.failure = reason;
		logger::error("[Terrain Tessellation] Native terrain fallback: {}", reason);
	} catch (...) {
		// Native fallback remains valid even when diagnostics cannot allocate.
	}
}

void TerrainTessellation::ResetTemporalHistory() noexcept
{
	// Reserve whole-image invalidation for feature changes or unreconstructable material data.
	if (!runtime->historyReset) {
		if (globals::state)
			globals::state->permutationData.TerrainHistoryReset = 1;
		if (globals::features::upscaling.loaded)
			globals::features::upscaling.RequestHistoryReset();
		runtime->historyReset = true;
	}
}

void TerrainTessellation::SetupResources()
try {
	auto& data = *runtime;
	if (data.failed.load(std::memory_order_acquire))
		return;
	if (data.ready.load(std::memory_order_acquire)) {
		if (data.setupDevice != globals::d3d::device || data.setupContext != globals::d3d::context) {
			data.ready.store(false, std::memory_order_release);
			data.retireResources.store(true, std::memory_order_release);
			Fail("The graphics device or context changed. Terrain Tessellation requires a game restart", true);
		}
		return;
	}
	data.context = nullptr;
	data.constants = nullptr;
	if (!globals::d3d::device || globals::d3d::device->GetFeatureLevel() < D3D_FEATURE_LEVEL_11_0 ||
		!globals::d3d::context || FAILED(globals::d3d::context->QueryInterface(__uuidof(ID3D11DeviceContext1), data.context.put_void()))) {
		Fail("D3D11 tessellation or constant-buffer range support is unavailable", true);
		return;
	}
	D3D11_FEATURE_DATA_D3D11_OPTIONS options{};
	if (FAILED(globals::d3d::device->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS, &options, sizeof(options))) || !options.ConstantBufferOffsetting) {
		Fail("The graphics driver cannot preserve terrain constant-buffer ranges", true);
		return;
	}
	if (!data.cache.InitializeDevice(globals::d3d::device)) {
		Fail("Terrain cache device identity could not be established", true);
		return;
	}
	D3D11_BUFFER_DESC description{};
	description.ByteWidth = sizeof(DrawConstants);
	description.Usage = D3D11_USAGE_DYNAMIC;
	description.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
	description.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
	if (FAILED(globals::d3d::device->CreateBuffer(&description, nullptr, data.constants.put()))) {
		Fail("Unable to allocate terrain draw constants");
		return;
	}
	Util::SetResourceName(data.constants.get(), "TerrainTessellation::DrawConstants");
	static bool installed = false;
	if (!installed) {
		const auto indexed = Util::InstallVirtualFunctionHook(globals::d3d::context, 12,
			reinterpret_cast<void**>(&Hooks::DrawIndexed::func), reinterpret_cast<void*>(&Hooks::DrawIndexed::thunk));
		const auto instanced = Util::InstallVirtualFunctionHook(globals::d3d::context, 20,
			reinterpret_cast<void**>(&Hooks::DrawIndexedInstanced::func), reinterpret_cast<void*>(&Hooks::DrawIndexedInstanced::thunk));
		if (indexed.error != NO_ERROR || instanced.error != NO_ERROR) {
			Fail("Unable to install terrain draw hooks", true);
			return;
		}
		installed = true;
	}
	data.setupDevice = globals::d3d::device;
	data.setupContext = globals::d3d::context;
	data.ready.store(true, std::memory_order_release);
} catch (const std::exception& error) {
	Fail(error.what());
} catch (...) {
	Fail("Terrain resource initialization failed");
}

void TerrainTessellation::PostPostLoad()
try {
	if (GetModuleHandleW(L"SmoothTerrain.dll")) {
		DisableForConflict("SmoothTerrain.dll");
		return;
	}
	if (!TerrainTessellationDecals::Install()) {
		Fail("Terrain decal protection could not be installed", true);
		return;
	}
	const auto install = []<class Hook>(auto table, size_t slot) {
		return Util::InstallNativeVirtualFunctionHook(table.address(), slot,
				   reinterpret_cast<void**>(&Hook::func), reinterpret_cast<void*>(&Hook::thunk))
		           .error == NO_ERROR;
	};
	if (!install.operator()<Hooks::SetupGeometry<false>>(RE::VTABLE_BSLightingShader[0], 6) ||
		!install.operator()<Hooks::RestoreGeometry<false>>(RE::VTABLE_BSLightingShader[0], 7) ||
		!install.operator()<Hooks::SetupGeometry<true>>(RE::VTABLE_BSUtilityShader[0], 6) ||
		!install.operator()<Hooks::RestoreGeometry<true>>(RE::VTABLE_BSUtilityShader[0], 7))
		Fail("Unable to install terrain geometry hooks", true);
} catch (const std::exception& error) {
	Fail(error.what(), true);
} catch (...) {
	Fail("Terrain hook initialization failed", true);
}

void TerrainTessellation::ClearShaderCache()
{
	runtime->clearShaders.store(true, std::memory_order_release);
}

TerrainTessellation::RecoveryStatus TerrainTessellation::GetRecoveryStatus() const
{
	if (!loaded)
		return {};
	const auto& data = *runtime;
	const auto cache = data.cache.GetStatus();
	const bool safetyAvailable = TerrainTessellationDecals::IsAvailable();
	const bool failed = data.failed.load(std::memory_order_acquire) || data.decalRetryAvailable.load(std::memory_order_acquire) || cache.failed || cache.deviceRemoved || !safetyAvailable;
	RecoveryStatus status;
	status.restartRequired = failed && (data.restartRequired.load(std::memory_order_acquire) ||
										   !data.ready.load(std::memory_order_acquire) || cache.deviceRemoved || !safetyAvailable);
	status.retryPending = data.retryPending.load(std::memory_order_acquire);
	status.retryAvailable = failed && !status.restartRequired && !status.retryPending;
	return status;
}

bool TerrainTessellation::RequestRetry()
{
	if (!GetRecoveryStatus().retryAvailable)
		return false;
	bool expected = false;
	return runtime->retryPending.compare_exchange_strong(expected, true, std::memory_order_acq_rel);
}

void TerrainTessellation::ProcessRetry()
{
	auto& data = *runtime;
	if (!data.retryPending.load(std::memory_order_acquire))
		return;
	if (!loaded || !data.ready.load(std::memory_order_acquire) || GetRecoveryStatus().restartRequired) {
		data.retryPending.store(false, std::memory_order_release);
		return;
	}
	if (globals::state->IsMainOrLoadingMenuOpen() || globals::state->IsSaveLoadSafeModeActive() ||
		globals::state->isMapMenuOpen || globals::shaderCache->IsCompiling())
		return;
	if (!globals::d3d::device || globals::d3d::device != data.setupDevice ||
		globals::d3d::context != data.setupContext || FAILED(globals::d3d::device->GetDeviceRemovedReason())) {
		data.ready.store(false, std::memory_order_release);
		data.retireResources.store(true, std::memory_order_release);
		Fail("The graphics device or context is no longer valid. Terrain Tessellation requires a game restart", true);
		return;
	}
	// Retire old admissions and generations before admitting captures for the rebuilt surface.
	ResetTemporalHistory();
	data.decals.Clear();
	data.decalRetryAvailable.store(false, std::memory_order_release);
	data.cache.Update(false, true);
	data.admissions.clear();
	data.clearShaders.store(true, std::memory_order_release);
	data.previousEnabled = false;
	{
		const std::lock_guard lock(data.statusMutex);
		data.failure.clear();
	}
	data.failed.store(false, std::memory_order_release);
	data.retryPending.store(false, std::memory_order_release);
	logger::info("[Terrain Tessellation] Retrying with rebuilt terrain resources and shader stages");
}

void TerrainTessellation::Reset()
try {
	auto& data = *runtime;
	if (!requestedEnabled.load(std::memory_order_acquire) && !settingsPending.load(std::memory_order_acquire) &&
		!data.previousEnabled && !data.frameEnabled && !data.retireResources.load(std::memory_order_acquire) &&
		!data.clearShaders.load(std::memory_order_acquire) && !data.retryPending.load(std::memory_order_acquire) && !data.pipelines.Waiting()) {
		data.historyReset = false;
		globals::state->permutationData.TerrainHistoryReset = 0;
		TerrainTessellationDecals::AdvanceFrame();
		return;
	}
	if (settingsPending.load(std::memory_order_acquire))
		settingsPending.store(false, std::memory_order_release);
	CS_PROFILE_CPU_SCOPE("TerrainTessellation::PrepareFrame");
	EndPass();
	TerrainTessellationDecals::AdvanceFrame();
	data.historyReset = false;
#ifdef DEVBENCH_BRIDGE_ENABLED
	{
		const std::lock_guard lock(data.statusMutex);
		data.publishedDecalDiagnostics = data.decalDiagnostics;
		data.publishedSharedCells = data.borders.JoinedCells();
	}
	data.decalDiagnostics = {};
	data.decalDiagnostics.frame = data.frameIndex + 1;
#endif
	globals::state->permutationData.TerrainHistoryReset = 0;
	if (data.retireResources.exchange(false, std::memory_order_acq_rel)) {
		data.materials.Clear();
		data.borders.Clear();
		data.decals.Clear();
		data.cache.Clear();
		data.pipelines.Clear();
		data.admissions.clear();
		data.constants = nullptr;
		data.decalConstants = nullptr;
		data.context = nullptr;
		data.previousEnabled = false;
#ifdef DEVBENCH_BRIDGE_ENABLED
		data.pipelineCount.store(0, std::memory_order_relaxed);
#endif
	}
	ProcessRetry();
	++data.frameIndex;
	std::erase_if(data.admissions, [&](const auto& entry) { return entry.second.frame + 1 < data.frameIndex; });
	const auto settings = GetSettings();
	if (data.reusePatchSurface != settings.ReusePatchSurface) {
		if (data.previousEnabled)
			ResetTemporalHistory();
		data.borders.Clear();
	}
	data.reusePatchSurface = settings.ReusePatchSurface;
	data.pipelines.SetReusePatchSurface(settings.ReusePatchSurface);
	const auto shadowMaxFactor = settings.SeparateShadowDetail ? settings.ShadowMaxFactor : 0u;
	if (data.previousEnabled && data.shadowMaxFactor != shadowMaxFactor)
		ResetTemporalHistory();
	data.shadowMaxFactor = shadowMaxFactor;
	const uint32_t preparationConfiguration = uint32_t(settings.Enabled) | (uint32_t(settings.PatchCulling) << 1) |
	                                          (uint32_t(settings.AggressiveCulling) << 2) | (uint32_t(settings.MaterialDisplacement) << 3) | (settings.DecalMode << 4) | (uint32_t(settings.SharedBorders) << 6);
	if (data.preparationConfiguration != preparationConfiguration) {
		data.pipelines.CancelPreparation();
		data.preparationConfiguration = preparationConfiguration;
	}
	const auto materialFrame = TerrainTessellationMaterial::CaptureFrame(settings);
	if (data.previousEnabled && data.materialFrame != materialFrame)
		ResetTemporalHistory();
	data.materialFrame = materialFrame;
	TerrainTessellationDecals::RequestSurfaceTracking(settings.Enabled && settings.DecalMode != TerrainTessellationDecals::ProtectChunk);
	if (data.previousEnabled && data.decalMode != settings.DecalMode)
		ResetTemporalHistory();
	data.decalMode = settings.DecalMode;
	const bool available = loaded && data.ready.load(std::memory_order_acquire) && !data.failed.load(std::memory_order_acquire) &&
	                       TerrainTessellationDecals::IsAvailable() &&
	                       globals::shaderCache->IsEnabled() && globals::state->enableVShaders && globals::state->enablePShaders &&
	                       globals::state->ShaderEnabled(RE::BSShader::Type::Lighting) && globals::state->ShaderEnabled(RE::BSShader::Type::Utility) &&
	                       !globals::state->IsMainOrLoadingMenuOpen() && !globals::state->IsSaveLoadSafeModeActive() && !globals::state->isMapMenuOpen;
	const bool requestedSmoothing = TerrainTessellationPolicy::RequiresStages(settings);
	const bool async = globals::shaderCache->IsAsync() && requestedSmoothing && available;
	data.pipelines.SetAsynchronous(async);
	data.asyncPreparation.store(async, std::memory_order_release);
	const bool warming = available && requestedSmoothing && !data.previousEnabled && globals::shaderCache->IsCompiling();
	data.warming.store(warming, std::memory_order_relaxed);
	const bool currentEnabled = available && !warming && requestedSmoothing;
	data.frame.previousPlayerRange = data.frame.playerRange;
	data.frame.previousSurface = data.frame.surface;
	data.frame.previousShape = data.frame.shape;
	data.frame.previousMaterial = data.frame.material;
	data.frame.material = { float(materialFrame.mode), float(materialFrame.factor), materialFrame.strength, materialFrame.variation ? 1.0f : 0.0f };
	data.frameEnabled = currentEnabled;
	data.cache.Update(data.frameEnabled, !settings.Enabled, materialFrame.mode != 0);
	data.frameEnabled = data.frameEnabled && data.cache.IsEnabled();
	if (data.clearShaders.exchange(false, std::memory_order_acq_rel) || data.defineGeneration != globals::state->GetShaderDefinesGeneration()) {
		data.decals.Clear();
		data.pipelines.Clear();
		data.borders.Clear();
#ifdef DEVBENCH_BRIDGE_ENABLED
		data.pipelineCount.store(0, std::memory_order_relaxed);
#endif
		data.defineGeneration = globals::state->GetShaderDefinesGeneration();
	}
	data.pipelines.AdvanceFrame();
	data.warming.store(warming || data.pipelines.Waiting(), std::memory_order_relaxed);
	if (data.frameEnabled) {
		auto* player = RE::PlayerCharacter::GetSingleton();
		auto* camera = RE::PlayerCamera::GetSingleton();
		if (!player || !camera || !camera->cameraRoot || !FinitePosition(player->GetPosition()) || !FinitePosition(camera->cameraRoot->world.translate)) {
			data.frameEnabled = false;
		} else {
			const auto position = player->GetPosition();
			const auto eye = camera->cameraRoot->world.translate;
			data.frame.playerRange = { position.x, position.y, position.z, settings.Range };
			data.frame.eyePosition = { eye.x, eye.y, eye.z, 0 };
			float projection = std::abs(globals::game::frameBufferCached.GetCameraProjUnjittered()._22);
			if (globals::game::isVR)
				projection = std::max(projection, std::abs(globals::game::frameBufferCached.GetCameraProjUnjittered(1)._22));
			const float height = Util::ConvertToDynamic(globals::state->screenSize).y;
			const float pixelScale = height * projection * 0.5f;
			if (!Util::IsFinite(pixelScale) || pixelScale <= 0)
				data.frameEnabled = false;
			if (currentEnabled)
				data.frame.quality = { float(settings.FixedFactor), float(settings.AdaptiveMaxFactor), settings.AdaptiveErrorPixels, float(settings.Mode) };
			data.frame.surface = { currentEnabled ? settings.Strength : 0.0f, settings.RiseLimit, settings.FadeFraction, pixelScale };
			data.automaticCulling = settings.AutomaticCulling;
			data.frame.worldOrigin.w = settings.PatchCulling ? (settings.AggressiveCulling ? 3.0f : 1.0f) : 0.0f;
			data.frame.shape = { settings.Curvature, settings.SmoothingRadius, settings.SmoothingAmount, settings.SurfaceNormals ? 1.0f : 0.0f };
			// Motion vectors cannot describe changed normals at stationary terrain knots.
			if (data.frameEnabled && (data.previousEnabled ? SurfaceLightingChanged(data.frame) : data.frame.shape.w != 0))
				ResetTemporalHistory();
			if (!data.previousEnabled) {
				data.frame.previousPlayerRange = data.frame.playerRange;
				data.frame.previousSurface = data.frame.surface;
				data.frame.previousSurface.x = 0;
				data.frame.previousShape = data.frame.shape;
			}
		}
	}
	if (data.previousEnabled && !data.frameEnabled)
		ResetTemporalHistory();
	data.decals.Prepare(data.setupDevice, data.cache, data.frame.playerRange.x, data.frame.playerRange.y, data.frame.playerRange.w,
		data.frameEnabled && data.decalMode == TerrainTessellationDecals::FollowTerrain,
		data.pipelines.PreparingDraws() || globals::shaderCache->IsCompiling());
	data.borders.BeginFrame(data.frameEnabled && settings.SharedBorders && materialFrame.mode == 0,
		data.frameIndex, settings.PatchCulling ? (settings.AggressiveCulling ? 2u : 1u) : 0u,
		data.frame.playerRange.x, data.frame.playerRange.y, data.frame.playerRange.w, data.frameEnabled && async);
	data.decalRetryAvailable.store(data.decals.NeedsRetry(), std::memory_order_release);
	data.previousEnabled = data.frameEnabled;
	data.stagesRequired.store(data.frameEnabled, std::memory_order_release);
	if (!settings.Enabled)
		data.admissions.clear();
#ifdef DEVBENCH_BRIDGE_ENABLED
	{
		const std::lock_guard lock(data.statusMutex);
		data.published = settings;
	}
#endif
} catch (const std::exception& error) {
	Fail(error.what());
} catch (...) {
	Fail("Terrain frame preparation failed");
}

void TerrainTessellation::CaptureLand(RE::TESObjectLAND* land)
{
	if (loaded && requestedEnabled.load(std::memory_order_acquire))
		runtime->cache.CaptureLand(land);
}

void TerrainTessellation::BeginPass(RE::BSShader* shader, RE::BSRenderPass* pass)
{
	if (!runtime->frameEnabled && !runtime->quad)
		return;
	try {
		EndPass();
		auto& data = *runtime;
		if (!loaded || !data.frameEnabled || data.drawing || !shader || !pass || !pass->geometry || !pass->shaderProperty)
			return;
		TerrainTessellationDecalPatches::Draw* decal = nullptr;
		if (!pass->shaderProperty->flags.all(RE::BSShaderProperty::EShaderPropertyFlag::kMultiTextureLandscape)) {
			if (data.decalMode != TerrainTessellationDecals::FollowTerrain)
				return;
			decal = data.decals.Find(pass->geometry);
			if (!decal)
				return;
		}
		auto quad = decal ? decal->quad : data.cache.Find(pass->geometry);
		if (!quad || !InRange(*quad, data.frame.playerRange))
			return;
		auto* terrainGeometry = decal ? quad->geometry.get() : pass->geometry;
		if (data.admissions.size() >= 8192 && !data.admissions.contains(terrainGeometry)) {
			Fail("Terrain frame admission exceeds its bounded geometry count");
			return;
		}
		auto& admission = data.admissions[terrainGeometry];
		if (admission.frame != data.frameIndex || admission.quad != quad) {
			// Mixed native/tessellated passes cannot provide a coherent displaced previous surface.
			const bool previousSmoothed = admission.frame + 1 == data.frameIndex && admission.quad == quad && admission.smoothed && !admission.nativeFallback;
			const bool previousSharedBorders = previousSmoothed && admission.sharedBorders;
			const auto previousFootprints = previousSmoothed ? admission.footprints : TerrainTessellationDecals::Footprints{};
			const bool previousMaterial = previousSmoothed && admission.materialApplied;
			const bool retainedMaterial = previousSmoothed && admission.materialFullDetail;
			const auto previousPasses = admission.frame + 1 == data.frameIndex && admission.quad == quad && admission.materialPasses.count ?
			                                admission.materialPasses :
			                                TerrainTessellationMaterialWork::Passes{ TerrainTessellationMaterialWork::InitialPasses };

			auto material = admission.quad == quad ? admission.material : nullptr;
			// Every pass uses one surface, even if a decal is collected between depth and colour.
			admission = { quad, data.frameIndex, false, previousSmoothed, false };
			// Previous surface state keeps chunk transitions local to their motion vectors.
			admission.previousFootprints = previousFootprints;
			admission.previousSharedBorders = previousSharedBorders;
			admission.previousMaterial = previousMaterial;
			admission.material = std::move(material);
			// A cell-wide decision also freezes decal changes between sibling draws.
			admission.sharedBorders = data.borders.Shared(*quad, *pass, data.cache, data.pipelines);
			if (!admission.sharedBorders && data.decalMode == TerrainTessellationDecals::ProtectChunk) {
				admission.decalProtected = TerrainTessellationDecals::IsProtected(terrainGeometry);
#ifdef DEVBENCH_BRIDGE_ENABLED
				if (admission.decalProtected)
					data.decalDiagnostics.Reject(TerrainTessellationDecals::IsAvailable() ? TerrainTessellationDecals::Reason::ChunkMode : TerrainTessellationDecals::Reason::TrackingUnavailable);
#endif
			} else if (!admission.sharedBorders) {
				const auto snapshots = TerrainTessellationDecals::GetSnapshots(terrainGeometry);
				admission.footprints.protectChunk = snapshots.protectChunk;
				for (size_t index = 0; index < snapshots.count; ++index) {
					const auto& snapshot = snapshots.entries[index];
					if (data.decalMode != TerrainTessellationDecals::FollowTerrain || snapshot.sourceCount != 1 ||
						!data.decals.CanFollow(*snapshot.surface, *quad)) {
						admission.footprints.Add(snapshot.footprint.Aligned(quad->worldOrigin.x, quad->worldOrigin.y));
#ifdef DEVBENCH_BRIDGE_ENABLED
						if (!snapshots.protectChunk) {
							using enum TerrainTessellationDecals::Reason;
							const auto reason = !snapshot.footprint.valid                                  ? UnknownCoverage :
							                    data.decalMode != TerrainTessellationDecals::FollowTerrain ? FootprintMode :
							                    snapshot.sourceCount != 1                                  ? MultipleSources :
							                                                                                 data.decals.FollowingFailure(*snapshot.surface, *quad);
							data.decalDiagnostics.Reject(reason);
						}
#endif
					}
				}
				admission.decalProtected = admission.footprints.protectChunk;
#ifdef DEVBENCH_BRIDGE_ENABLED
				if (snapshots.protectChunk)
					data.decalDiagnostics.Reject(snapshots.reason);
				if (!admission.decalProtected)
					data.decalDiagnostics.footprints += admission.footprints.count;
#endif
			}
#ifdef DEVBENCH_BRIDGE_ENABLED
			data.decalDiagnostics.chunks += admission.decalProtected;
#endif
			if (!admission.decalProtected && data.materialFrame.mode != 0 && data.materialFrame.strength > 0) {
				bool changed = false;
				data.materials.Prepare(admission.material, *quad, data.materialFrame, *data.setupDevice, *data.context, changed);
				if (admission.material->ready) {
					admission.materialSelected = true;
					admission.materialFullDetail = data.SelectMaterialDetail(admission, previousPasses, retainedMaterial);
					admission.materialFactor = admission.materialFullDetail ? data.materialFrame.factor : TerrainTessellationPolicy::MinimumMaterialFactor;
				}

#ifdef DEVBENCH_BRIDGE_ENABLED
				data.materialSnapshots[size_t(admission.material->ready && !admission.materialFullDetail ? TerrainTessellationMaterial::Reason::AutomaticCost : admission.material->reason)].fetch_add(1, std::memory_order_relaxed);
#endif
				// Replaced height inputs cannot reconstruct displacement that was actually rendered.
				if (changed && previousMaterial)
					ResetTemporalHistory();
			} else {
				admission.material.reset();
			}
			// Freeze one complete surface before any depth, colour or shadow draw can displace this chunk.
			if (!admission.decalProtected && !admission.sharedBorders && (data.frame.surface.x > 0 || admission.materialSelected)) {
				const bool footprints = admission.footprints.count != 0 || admission.previousFootprints.count != 0;
				admission.nativeFallback = !data.borders.Ready(*quad, decal ? nullptr : pass, data.pipelines, footprints, admission.materialSelected);
				if (admission.nativeFallback && (data.pipelines.Waiting() || globals::shaderCache->IsCompiling()))
					data.warming.store(true, std::memory_order_relaxed);
			}
		}
		if (!decal && admission.materialSelected && data.UsesAutomaticMaterialDetail())
			admission.materialPasses.Begin();
		if (admission.decalProtected)
			return;
		if (data.frame.surface.x <= 0 && !admission.materialSelected)
			return;
		data.decal = decal;
		data.admission = &admission;
		data.quad = std::move(quad);
		data.shader = shader;
		activePass.store(true, std::memory_order_release);
	} catch (const std::exception& error) {
		Fail(error.what());
	} catch (...) {
		Fail("Terrain pass admission failed");
	}
}

void TerrainTessellation::EndPass()
{
	if (!runtime->quad)
		return;
	activePass.store(false, std::memory_order_release);
	runtime->quad.reset();
	runtime->admission = nullptr;
	runtime->shader = nullptr;
	runtime->decal = nullptr;
}

bool TerrainTessellation::RetainNativeDraw()
{
	auto& data = *runtime;
	data.warming.store(true, std::memory_order_relaxed);
	if (data.decal) {
		data.decal->waitingForShaders = true;
		// A native decal needs the next frame's footprint if its ground has already moved.
		if (data.admission->smoothed)
			return true;
	}
	data.admission->nativeFallback = true;
	return false;
}

bool TerrainTessellation::Draw(UINT indexCount, UINT instances, UINT startIndex, INT baseVertex, UINT startInstance)
{
	auto& data = *runtime;
	if (data.drawing || !data.frameEnabled || !data.quad || !data.admission || !data.shader)
		return false;
	const auto maximumInstances = globals::game::isVR ? 2u : 1u;
	const auto reject = [&](std::string_view reason) {
		if (data.decal) {
			if (!data.decal->rejected)
				logger::warn("Terrain Tessellation retained decal footprint protection: {}", reason);
			data.decal->rejected = true;
			data.decal->retryable = true;
#ifdef DEVBENCH_BRIDGE_ENABLED
			data.decal->reason = TerrainTessellationDecals::Reason::DrawState;
#endif
			data.decalRetryAvailable.store(true, std::memory_order_release);
			// The ground already moved; suppress this decal until its next-frame footprint is protected.
			return true;
		} else {
			Fail(reason);
		}
		return false;
	};
	if (data.decal && !data.decal->Valid())
		return reject("The prepared decal geometry or bounds changed");
	const auto nativeCount = data.decal ? data.decal->triangles * 3 : TerrainTessellationCache::NativeIndexCount;
	if (indexCount != nativeCount || startIndex != 0 || baseVertex != 0 ||
		instances == 0 || instances > maximumInstances || startInstance >= maximumInstances || instances > maximumInstances - startInstance) {
		return reject("A terrain pass uses an incompatible indexed draw layout");
	}
	const auto& selected = globals::state->techniqueShaderSelection;
	const bool matchingShader = globals::state->currentShader == data.shader;
	const bool shadowMap = matchingShader && data.RecordDraw(instances);
	// Native draws still supply workload observations, without querying or changing GPU state.
	if (data.admission->nativeFallback && !data.admission->smoothed && !data.decal)
		return false;
	if (!matchingShader || !selected.vertex) {
		if (data.pipelines.IsAsynchronous())
			return RetainNativeDraw();
		return reject("A required terrain vertex shader is unavailable");
	}
	try {
		const auto depthBinding = globals::features::terrainBlending.GetTerrainDepthBinding();
		if (depthBinding.shader && data.shader->shaderType.get() != RE::BSShader::Type::Utility) {
			return reject("A terrain depth shader replacement is active outside a depth pass");
		}
		const bool footprints = data.admission->footprints.count != 0 || data.admission->previousFootprints.count != 0;
		const bool decalParameters = footprints || data.decal;

		auto* context = data.context.get();
		winrt::com_ptr<ID3D11PixelShader> pixelShader;
		context->PSGetShader(pixelShader.put(), nullptr, nullptr);
		if ((!selected.pixel && !selected.pixelCleared) ||
			pixelShader.get() != (selected.pixel ? REX::W32::AsReal(selected.pixel->shader) : nullptr)) {
			if (data.pipelines.IsAsynchronous())
				return RetainNativeDraw();
			return reject("A required terrain material or depth pixel shader is unavailable");
		}
		winrt::com_ptr<ID3D11GeometryShader> geometryShader;
		context->GSGetShader(geometryShader.put(), nullptr, nullptr);
		if (geometryShader) {
			return reject("Another geometry shader is active on a terrain pass");
		}
		winrt::com_ptr<ID3D11Buffer> vertices;
		UINT stride = 0, offset = 0;
		context->IAGetVertexBuffers(0, 1, vertices.put(), &stride, &offset);
		auto* expectedVertices = data.decal ? data.decal->vertices.get() : data.quad->originalVertexBuffer;
		const auto expectedStride = data.decal ? data.decal->stride : TerrainTessellationCache::VertexStride;
		if (vertices.get() != expectedVertices || stride != expectedStride || offset != 0) {
			return reject("A terrain pass changed the validated native vertex layout");
		}
		TerrainTessellationD3D::DrawState restore(context, decalParameters, data.decal != nullptr);
		auto* expectedVertex = depthBinding.shader ? depthBinding.shader : REX::W32::AsReal(selected.vertex->shader);
		auto* expectedIndices = data.decal ? data.decal->indices.get() : data.quad->originalIndexBuffer;
		if (const auto* reason = restore.NativeFailureReason(expectedVertex, expectedIndices)) {
			return reject(reason);
		}
		const auto viewConstants = static_cast<UINT>(globals::game::isVR ? sizeof(globals::FrameBufferVR) / 16 : sizeof(globals::FrameBuffer) / 16);
		const bool matchingView = restore.UsesFrameBuffer(*globals::game::perFrame, viewConstants);
		const auto shadowLimit = shadowMap ? data.shadowMaxFactor : 0u;
		const auto cullingMode = data.SelectCullingMode(matchingView, instances, shadowLimit);
		const bool materialDisplacement = data.admission->materialSelected;
		bool preparing = false;
		const auto* pipeline = data.pipelines.Get(*data.shader, selected.vertexDescriptor, depthBinding.offsetDepth, footprints, data.decal != nullptr, cullingMode, materialDisplacement, &preparing);
		if (preparing)
			return RetainNativeDraw();
		if (!pipeline) {
			return reject(std::format("Unsupported terrain shader pass {} descriptor {:08X}", uint32_t(data.shader->shaderType.get()), selected.vertexDescriptor));
		}
		// Continue discovering variants, but never start moving a chunk after a native pass this frame.
		if (data.admission->nativeFallback)
			return data.decal && data.admission->smoothed ? RetainNativeDraw() : false;
#ifdef DEVBENCH_BRIDGE_ENABLED
		data.pipelineCount.store(data.pipelines.Size(), std::memory_order_relaxed);
#endif
		const bool patchCulling = pipeline->patchCulling && data.quad->cell->patchBoundsView;
		DrawConstants constants = data.DetailConstants(*data.admission, shadowLimit);
		// A newly cached or unprotected quad was native even when smoothing was globally enabled.
		if (!data.admission->previousSmoothed)
			constants.previousSurface.x = 0;
		const auto& quad = *data.quad;
		constants.worldOrigin = { quad.worldOrigin.x, quad.worldOrigin.y, quad.worldOrigin.z, patchCulling ? data.frame.worldOrigin.w : 0.0f };
		if (constants.worldOrigin.w > 1 && restore.DepthClipEnabled())
			constants.worldOrigin.w += 4;
		constants.eyePosition.w = depthBinding.offsetDepth ? 5.0f : 0.0f;
		constants.quadBounds = { quad.modelMinimum.x, quad.modelMinimum.y, quad.modelMaximum.x, quad.modelMaximum.y };
		constexpr float cellHalfExtent = TerrainTessellationSurface::QuadSize;
		constexpr float4 cellBounds{ -cellHalfExtent, -cellHalfExtent, cellHalfExtent, cellHalfExtent };
		constants.previousQuadBounds = data.admission->previousSharedBorders ? cellBounds : constants.quadBounds;
		if (data.admission->sharedBorders)
			constants.quadBounds = cellBounds;
		if (decalParameters) {
			if (!data.decalConstants) {
				D3D11_BUFFER_DESC description{};
				description.ByteWidth = sizeof(TerrainTessellationDecals::SurfaceConstants);
				description.Usage = D3D11_USAGE_DYNAMIC;
				description.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
				description.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
				DX::ThrowIfFailed(data.setupDevice->CreateBuffer(&description, nullptr, data.decalConstants.put()));
				Util::SetResourceName(data.decalConstants.get(), "TerrainTessellation::DecalParameters");
			}
			TerrainTessellationDecals::SurfaceConstants decals{};
			decals.counts = { float(data.admission->footprints.count), float(data.admission->previousFootprints.count), TerrainTessellationDecals::FootprintFade, 0 };
			decals.footprints = data.admission->footprints.bounds;
			decals.previousFootprints = data.admission->previousFootprints.bounds;
			if (data.decal)
				decals.terrainToDecal = data.decal->terrainToDecal;
			D3D11_MAPPED_SUBRESOURCE mapped{};
			DX::ThrowIfFailed(context->Map(data.decalConstants.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped));
			std::memcpy(mapped.pData, &decals, sizeof(decals));
			context->Unmap(data.decalConstants.get(), 0);
		}
		D3D11_MAPPED_SUBRESOURCE mapped{};
		const auto result = context->Map(data.constants.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
		if (FAILED(result)) {
			return reject(std::format("Terrain constants upload failed: 0x{:08X}", uint32_t(result)));
		}
		std::memcpy(mapped.pData, &constants, sizeof(constants));
		context->Unmap(data.constants.get(), 0);
		CS_GPU_PASS_INDEXED(pipeline->pass,
			"TerrainTessellation::Material", "TerrainTessellation::Depth", "TerrainTessellation::OffsetDepth",
			"TerrainTessellation::ShadowMap", "TerrainTessellation::ShadowMask", "TerrainTessellation::Utility", "TerrainTessellation::Decal");
		data.drawing = true;
		const SKSE::stl::scope_exit finish([&] { data.drawing = false; });
		restore.BindDomainConstants();
		if (materialDisplacement) {
			const auto& material = *data.admission->material;
			std::array<ID3D11ShaderResourceView*, 7> views{};
			for (size_t layer = 0; layer < material.heights.size(); ++layer)
				views[layer] = material.heights[layer].get();
			views.back() = material.attributes.get();
			restore.BindMaterial(material.constants.get(), views.data(), data.materials.Sampler());
		}
		if (patchCulling) {
			restore.BindCullConstants();
			auto* bounds = quad.cell->patchBoundsView.get();
			context->HSSetShaderResources(2, 1, &bounds);
		}
		auto* buffer = data.constants.get();
		context->HSSetConstantBuffers(3, 1, &buffer);
		context->DSSetConstantBuffers(3, 1, &buffer);
		if (decalParameters) {
			auto* decals = data.decalConstants.get();
			context->HSSetConstantBuffers(4, 1, &decals);
			context->DSSetConstantBuffers(4, 1, &decals);
		}
		auto* height = quad.cell->heightView.get();
		context->HSSetShaderResources(0, 1, &height);
		context->DSSetShaderResources(0, 1, &height);
		context->VSSetShader(pipeline->vertex.get(), nullptr, 0);
		context->HSSetShader(pipeline->hull.get(), nullptr, 0);
		context->DSSetShader(pipeline->domain.get(), nullptr, 0);
		context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_4_CONTROL_POINT_PATCHLIST);
		if (data.decal) {
			auto* patches = data.decal->patches.get();
			context->VSSetShaderResources(1, 1, &patches);
			context->DSSetShaderResources(1, 1, &patches);
			context->DrawInstanced(data.decal->triangles * 4, instances, 0, startInstance);
		} else {
			context->IASetIndexBuffer(quad.patchIndices.get(), DXGI_FORMAT_R16_UINT, 0);
			if (instances == 1 && startInstance == 0)
				context->DrawIndexed(TerrainTessellationCache::PatchIndexCount, 0, 0);
			else
				context->DrawIndexedInstanced(TerrainTessellationCache::PatchIndexCount, instances, 0, 0, startInstance);
			data.admission->smoothed = (constants.surface.x > 0 || materialDisplacement) && InRange(quad, constants.playerRange);
			data.admission->materialApplied = materialDisplacement;
		}
#ifdef DEVBENCH_BRIDGE_ENABLED
		if (data.decal)
			data.decalDiagnostics.Follow(data.decal->diagnosedFrame);
		data.drawCount.fetch_add(1, std::memory_order_relaxed);
#endif
		return true;
	} catch (const std::exception& error) {
		return reject(error.what());
	} catch (...) {
		return reject("Terrain drawing failed");
	}
}

Feature::SettingsHeaderStatus TerrainTessellation::GetSettingsHeaderStatus() const
{
	const auto recovery = GetRecoveryStatus();
	if (recovery.retryPending && !recovery.restartRequired)
		return { "Retry queued", false, "The current fallback remains active while loading or shader compilation finishes.", true };
	if (runtime->failed.load(std::memory_order_acquire)) {
		const std::lock_guard lock(runtime->statusMutex);
		return { recovery.restartRequired ? "Restart required" : "Native fallback", true, runtime->failure };
	}
	const auto cache = runtime->cache.GetStatus();
	const auto decals = TerrainTessellationDecals::GetStatus();
	if (const auto reason = ResourceFailure(cache, decals); !reason.empty())
		return { recovery.restartRequired ? "Restart required" : "Native fallback", true, std::string(reason) };
	if (runtime->warming.load(std::memory_order_relaxed))
		return { "Preparing shaders", false, "Missing terrain variants retain native rendering while shader preparation finishes.", true };
	if (runtime->decalRetryAvailable.load(std::memory_order_acquire))
		return { "Decal footprint fallback", true, "A decal could not follow the terrain. Its footprint stays native; Retry rebuilds the terrain and decal resources." };
	return Feature::GetSettingsHeaderStatus();
}

bool TerrainTessellation::IsPerformanceCostMeasurementReady() const
{
	const auto settings = GetSettings();
	if (!TerrainTessellationPolicy::RequiresStages(settings))
		return !runtime->stagesRequired.load(std::memory_order_acquire);
	return loaded && runtime->ready.load(std::memory_order_acquire) && !runtime->failed.load(std::memory_order_acquire) &&
	       !runtime->warming.load(std::memory_order_acquire) && runtime->stagesRequired.load(std::memory_order_acquire) &&
	       runtime->asyncPreparation.load(std::memory_order_acquire) == globals::shaderCache->IsAsync() &&
	       runtime->cache.IsEnabled() && TerrainTessellationDecals::IsAvailable();
}

#ifdef DEVBENCH_BRIDGE_ENABLED
uint32_t TerrainTessellation::GetSharedBorderCells() const
{
	const std::lock_guard lock(runtime->statusMutex);
	return runtime->publishedSharedCells;
}

TerrainTessellationDecals::Diagnostics TerrainTessellation::GetDecalDiagnostics() const
{
	const std::lock_guard lock(runtime->statusMutex);
	return runtime->publishedDecalDiagnostics;
}

json TerrainTessellation::GetStatus() const
{
	const auto& data = *runtime;
	const auto cache = data.cache.GetStatus();
	const auto decals = TerrainTessellationDecals::GetStatus();
	const auto resourceFailure = ResourceFailure(cache, decals);
	const auto recovery = GetRecoveryStatus();
	json materialSnapshots = json::object();
	for (size_t reason = 0; reason < data.materialSnapshots.size(); ++reason)
		materialSnapshots[TerrainTessellationMaterial::ReasonNames[reason]] = data.materialSnapshots[reason].load(std::memory_order_relaxed);
	const std::lock_guard lock(data.statusMutex);
	const auto& coverage = data.publishedDecalDiagnostics;
	json decalReasons = json::object();
	for (size_t reason = 0; reason < coverage.reasons.size(); ++reason)
		decalReasons[TerrainTessellationDecals::ReasonNames[reason]] = coverage.reasons[reason];
	return { { "available", loaded && data.ready.load(std::memory_order_acquire) && !data.failed.load(std::memory_order_acquire) && resourceFailure.empty() },
		{ "sharedBorderCells", data.publishedSharedCells },
		{ "decalCoverage", { { "frame", coverage.frame }, { "following", coverage.following }, { "footprintFallback", coverage.footprints }, { "wholeChunkFallback", coverage.chunks }, { "reasons", std::move(decalReasons) } } },
		{ "appliedSettings", data.published }, { "failure", data.failure.empty() ? std::string(resourceFailure) : data.failure },
		{ "cachedQuads", cache.cachedQuads }, { "readyQuads", cache.readyQuads }, { "rejectedQuads", cache.rejectedQuads },
		{ "cacheFailed", cache.failed }, { "deviceRemoved", cache.deviceRemoved },
		{ "retryAvailable", recovery.retryAvailable }, { "retryPending", recovery.retryPending }, { "restartRequired", recovery.restartRequired },
		{ "warmingShaders", data.warming.load(std::memory_order_relaxed) },
		{ "materialSnapshots", std::move(materialSnapshots) },
		{ "decals", { { "installed", decals.installed }, { "failed", decals.failed }, { "trackedDecals", decals.trackedDecals }, { "protectedQuads", decals.protectedQuads }, { "associations", decals.associations } } },
		{ "drawCount", data.drawCount.load(std::memory_order_relaxed) }, { "fallbackCount", data.fallbackCount.load(std::memory_order_relaxed) },
		{ "shaderVariants", data.pipelineCount.load(std::memory_order_relaxed) } };
}
#endif
