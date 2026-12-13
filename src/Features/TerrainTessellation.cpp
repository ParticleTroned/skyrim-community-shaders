#include "TerrainTessellation.h"

#include "Globals.h"
#include "GpuPass.h"
#include "ShaderCache.h"
#include "State.h"
#include "TerrainBlending.h"
#include "TerrainTessellation/TerrainTessellationCache.h"
#include "TerrainTessellation/TerrainTessellationDecals.h"
#include "TerrainTessellation/TerrainTessellationDrawState.h"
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
	};
	static_assert(sizeof(DrawConstants) == 160);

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
		if (playerRange.w == 0)
			return true;
		const auto& origin = quad.worldOrigin;
		const float x = std::clamp(playerRange.x - origin.x, quad.modelMinimum.x, quad.modelMaximum.x) - (playerRange.x - origin.x);
		const float y = std::clamp(playerRange.y - origin.y, quad.modelMinimum.y, quad.modelMaximum.y) - (playerRange.y - origin.y);
		return x * x + y * y < playerRange.w * playerRange.w;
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
	};
	TerrainTessellationCache cache;
	TerrainTessellationPipelines pipelines;
	ID3D11Device* setupDevice = nullptr;
	ID3D11DeviceContext* setupContext = nullptr;
	winrt::com_ptr<ID3D11DeviceContext1> context;
	winrt::com_ptr<ID3D11Buffer> constants;
	std::shared_ptr<const TerrainTessellationCache::Quad> quad;
	Admission* admission = nullptr;
	RE::BSShader* shader = nullptr;
	DrawConstants frame{};
	std::unordered_map<RE::BSGeometry*, Admission> admissions;
	uint64_t frameIndex = 0;
	bool frameEnabled = false, previousEnabled = false, drawing = false, historyReset = false;
	uint64_t defineGeneration = 0;
	std::atomic_bool failed{ false }, clearShaders{ false }, retireResources{ false }, ready{ false }, stagesRequired{ false }, warming{ false };
	std::atomic_bool retryPending{ false }, restartRequired{ false };
#ifdef DEVBENCH_BRIDGE_ENABLED
	std::atomic_uint64_t drawCount{ 0 }, fallbackCount{ 0 }, pipelineCount{ 0 };
	Settings published;
#endif
	mutable std::mutex statusMutex;
	std::string failure;
};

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
	const bool failed = data.failed.load(std::memory_order_acquire) || cache.failed || cache.deviceRemoved || !safetyAvailable;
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
	EndPass();
	TerrainTessellationDecals::AdvanceFrame();
	auto& data = *runtime;
	data.historyReset = false;
	globals::state->permutationData.TerrainHistoryReset = 0;
	if (data.retireResources.exchange(false, std::memory_order_acq_rel)) {
		data.cache.Clear();
		data.pipelines.Clear();
		data.admissions.clear();
		data.constants = nullptr;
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
	const bool available = loaded && data.ready.load(std::memory_order_acquire) && !data.failed.load(std::memory_order_acquire) &&
	                       TerrainTessellationDecals::IsAvailable() &&
	                       globals::shaderCache->IsEnabled() && globals::state->enableVShaders && globals::state->enablePShaders &&
	                       globals::state->ShaderEnabled(RE::BSShader::Type::Lighting) && globals::state->ShaderEnabled(RE::BSShader::Type::Utility) &&
	                       !globals::state->IsMainOrLoadingMenuOpen() && !globals::state->IsSaveLoadSafeModeActive() && !globals::state->isMapMenuOpen;
	const auto factorLimit = settings.Mode == TerrainTessellationPolicy::FixedMode ? settings.FixedFactor : settings.AdaptiveMaxFactor;
	const bool movesKnots = settings.SmoothingRadius > 0 && settings.SmoothingAmount > 0;
	const bool requestedSmoothing = settings.Enabled && settings.Strength > 0 && (factorLimit > 1 || movesKnots || settings.SurfaceNormals);
	const bool warming = available && requestedSmoothing && !data.previousEnabled && globals::shaderCache->IsCompiling();
	data.warming.store(warming, std::memory_order_relaxed);
	const bool currentEnabled = available && !warming && requestedSmoothing;
	data.frame.previousPlayerRange = data.frame.playerRange;
	data.frame.previousSurface = data.frame.surface;
	data.frame.previousShape = data.frame.shape;
	data.frameEnabled = currentEnabled;
	data.cache.Update(data.frameEnabled, !settings.Enabled);
	data.frameEnabled = data.frameEnabled && data.cache.IsEnabled();
	if (data.clearShaders.exchange(false, std::memory_order_acq_rel) || data.defineGeneration != globals::state->GetShaderDefinesGeneration()) {
		data.pipelines.Clear();
#ifdef DEVBENCH_BRIDGE_ENABLED
		data.pipelineCount.store(0, std::memory_order_relaxed);
#endif
		data.defineGeneration = globals::state->GetShaderDefinesGeneration();
	}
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
			const float height = Util::ConvertToDynamic({ 0, float(globals::game::graphicsState->screenHeight) }).y;
			const float pixelScale = height * projection * 0.5f;
			if (!Util::IsFinite(pixelScale) || pixelScale <= 0)
				data.frameEnabled = false;
			if (currentEnabled)
				data.frame.quality = { float(settings.FixedFactor), float(settings.AdaptiveMaxFactor), settings.AdaptiveErrorPixels, float(settings.Mode) };
			data.frame.surface = { currentEnabled ? settings.Strength : 0.0f, settings.RiseLimit, settings.FadeFraction, pixelScale };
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
	data.previousEnabled = data.frameEnabled;
	data.stagesRequired.store(data.frameEnabled, std::memory_order_release);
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
	try {
		EndPass();
		auto& data = *runtime;
		if (!loaded || !data.frameEnabled || data.drawing || !shader || !pass || !pass->geometry || !pass->shaderProperty ||
			!pass->shaderProperty->flags.all(RE::BSShaderProperty::EShaderPropertyFlag::kMultiTextureLandscape))
			return;
		auto quad = data.cache.Find(pass->geometry);
		if (!quad || !InRange(*quad, data.frame.playerRange)) {
			const auto previous = data.admissions.find(pass->geometry);
			if (previous != data.admissions.end() && previous->second.smoothed && previous->second.frame + 1 == data.frameIndex)
				ResetTemporalHistory();
			return;
		}
		if (data.admissions.size() >= 8192 && !data.admissions.contains(pass->geometry)) {
			Fail("Terrain frame admission exceeds its bounded geometry count");
			return;
		}
		auto& admission = data.admissions[pass->geometry];
		if (admission.frame != data.frameIndex || admission.quad != quad) {
			const bool previousSmoothed = admission.frame + 1 == data.frameIndex && admission.quad == quad && admission.smoothed;
			// Every pass uses one surface, even if a decal is collected between depth and colour.
			admission = { quad, data.frameIndex, TerrainTessellationDecals::IsProtected(pass->geometry), previousSmoothed, false };
		}
		if (admission.decalProtected) {
			if (admission.previousSmoothed)
				ResetTemporalHistory();
			return;
		}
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
}

bool TerrainTessellation::Draw(UINT indexCount, UINT instances, UINT startIndex, INT baseVertex, UINT startInstance)
{
	auto& data = *runtime;
	if (data.drawing || !data.frameEnabled || !data.quad || !data.admission || !data.shader)
		return false;
	const auto maximumInstances = globals::game::isVR ? 2u : 1u;
	if (indexCount != TerrainTessellationCache::NativeIndexCount || startIndex != 0 || baseVertex != 0 ||
		instances == 0 || instances > maximumInstances || startInstance >= maximumInstances || instances > maximumInstances - startInstance) {
		Fail("A terrain pass uses an incompatible indexed draw layout");
		return false;
	}
	const auto& selected = globals::state->techniqueShaderSelection;
	if (globals::state->currentShader != data.shader || !selected.vertex) {
		Fail("A required terrain vertex shader is unavailable");
		return false;
	}
	try {
		const auto depthBinding = globals::features::terrainBlending.GetTerrainDepthBinding();
		if (depthBinding.shader && data.shader->shaderType.get() != RE::BSShader::Type::Utility) {
			Fail("A terrain depth shader replacement is active outside a depth pass");
			return false;
		}
		const auto* pipeline = data.pipelines.Get(*data.shader, selected.vertexDescriptor, depthBinding.offsetDepth);
		if (!pipeline) {
			Fail(std::format("Unsupported terrain shader pass {} descriptor {:08X}", uint32_t(data.shader->shaderType.get()), selected.vertexDescriptor));
			return false;
		}
#ifdef DEVBENCH_BRIDGE_ENABLED
		data.pipelineCount.store(data.pipelines.Size(), std::memory_order_relaxed);
#endif
		auto* context = data.context.get();
		winrt::com_ptr<ID3D11PixelShader> pixelShader;
		context->PSGetShader(pixelShader.put(), nullptr, nullptr);
		if ((!selected.pixel && !selected.pixelCleared) ||
			pixelShader.get() != (selected.pixel ? REX::W32::AsReal(selected.pixel->shader) : nullptr)) {
			Fail("A required terrain material or depth pixel shader is unavailable");
			return false;
		}
		winrt::com_ptr<ID3D11GeometryShader> geometryShader;
		context->GSGetShader(geometryShader.put(), nullptr, nullptr);
		if (geometryShader) {
			Fail("Another geometry shader is active on a terrain pass");
			return false;
		}
		winrt::com_ptr<ID3D11Buffer> vertices;
		UINT stride = 0, offset = 0;
		context->IAGetVertexBuffers(0, 1, vertices.put(), &stride, &offset);
		if (vertices.get() != data.quad->originalVertexBuffer || stride != TerrainTessellationCache::VertexStride || offset != 0) {
			Fail("A terrain pass changed the validated native vertex layout");
			return false;
		}
		TerrainTessellationD3D::DrawState restore(context);
		auto* expectedVertex = depthBinding.shader ? depthBinding.shader : REX::W32::AsReal(selected.vertex->shader);
		if (const auto* reason = restore.NativeFailureReason(expectedVertex, data.quad->originalIndexBuffer)) {
			Fail(reason);
			return false;
		}
		DrawConstants constants = data.frame;
		// A newly cached or unprotected quad was native even when smoothing was globally enabled.
		if (!data.admission->previousSmoothed)
			constants.previousSurface.x = 0;
		const auto& quad = *data.quad;
		constants.worldOrigin = { quad.worldOrigin.x, quad.worldOrigin.y, quad.worldOrigin.z, 1 };
		constants.quadBounds = { quad.modelMinimum.x, quad.modelMinimum.y, quad.modelMaximum.x, quad.modelMaximum.y };
		D3D11_MAPPED_SUBRESOURCE mapped{};
		const auto result = context->Map(data.constants.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
		if (FAILED(result)) {
			Fail(std::format("Terrain constants upload failed: 0x{:08X}", uint32_t(result)));
			return false;
		}
		std::memcpy(mapped.pData, &constants, sizeof(constants));
		context->Unmap(data.constants.get(), 0);
		CS_GPU_PASS("TerrainTessellation::Draw");
		data.drawing = true;
		const SKSE::stl::scope_exit finish([&] { data.drawing = false; });
		restore.BindDomainConstants();
		auto* buffer = data.constants.get();
		context->HSSetConstantBuffers(3, 1, &buffer);
		context->DSSetConstantBuffers(3, 1, &buffer);
		auto* height = quad.cell->heightView.get();
		context->HSSetShaderResources(0, 1, &height);
		context->DSSetShaderResources(0, 1, &height);
		context->VSSetShader(pipeline->vertex.get(), nullptr, 0);
		context->HSSetShader(pipeline->hull.get(), nullptr, 0);
		context->DSSetShader(pipeline->domain.get(), nullptr, 0);
		context->IASetIndexBuffer(quad.patchIndices.get(), DXGI_FORMAT_R16_UINT, 0);
		context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_4_CONTROL_POINT_PATCHLIST);
		if (instances == 1 && startInstance == 0)
			context->DrawIndexed(TerrainTessellationCache::PatchIndexCount, 0, 0);
		else
			context->DrawIndexedInstanced(TerrainTessellationCache::PatchIndexCount, instances, 0, 0, startInstance);
		data.admission->smoothed = constants.surface.x > 0 && InRange(quad, constants.playerRange);
#ifdef DEVBENCH_BRIDGE_ENABLED
		data.drawCount.fetch_add(1, std::memory_order_relaxed);
#endif
		return true;
	} catch (const std::exception& error) {
		Fail(error.what());
		return false;
	} catch (...) {
		Fail("Terrain drawing failed");
		return false;
	}
}

bool TerrainTessellation::RequiresSynchronousShader(RE::BSShader::Type type, uint32_t descriptor) const noexcept
{
	if (!loaded || !runtime->stagesRequired.load(std::memory_order_relaxed))
		return false;
	// Utility descriptors identify a pass, not its geometry; all must be ready before terrain can use them.
	if (type == RE::BSShader::Type::Utility)
		return true;
	if (type != RE::BSShader::Type::Lighting)
		return false;
	const auto technique = SIE::ShaderCache::GetLightingTechnique(descriptor);
	return technique == SIE::ShaderCache::LightingShaderTechniques::MTLand || technique == SIE::ShaderCache::LightingShaderTechniques::MTLandLODBlend;
}

Feature::SettingsHeaderStatus TerrainTessellation::GetSettingsHeaderStatus() const
{
	const auto recovery = GetRecoveryStatus();
	if (recovery.retryPending && !recovery.restartRequired)
		return { "Retry queued", false, "Native terrain remains active while loading or shader compilation finishes.", true };
	if (runtime->failed.load(std::memory_order_acquire)) {
		const std::lock_guard lock(runtime->statusMutex);
		return { recovery.restartRequired ? "Restart required" : "Native fallback", true, runtime->failure };
	}
	const auto cache = runtime->cache.GetStatus();
	const auto decals = TerrainTessellationDecals::GetStatus();
	if (const auto reason = ResourceFailure(cache, decals); !reason.empty())
		return { recovery.restartRequired ? "Restart required" : "Native fallback", true, std::string(reason) };
	if (runtime->warming.load(std::memory_order_relaxed))
		return { "Preparing shaders", false, "Native terrain remains active until shader compilation finishes.", true };
	return Feature::GetSettingsHeaderStatus();
}

bool TerrainTessellation::IsPerformanceCostMeasurementReady() const
{
	const auto settings = GetSettings();
	const auto factor = settings.Mode == TerrainTessellationPolicy::FixedMode ? settings.FixedFactor : settings.AdaptiveMaxFactor;
	if (!settings.Enabled || settings.Strength == 0 || factor == 1)
		return !runtime->stagesRequired.load(std::memory_order_acquire);
	return loaded && runtime->ready.load(std::memory_order_acquire) && !runtime->failed.load(std::memory_order_acquire) &&
	       !runtime->warming.load(std::memory_order_acquire) && runtime->stagesRequired.load(std::memory_order_acquire) &&
	       runtime->cache.IsEnabled() && TerrainTessellationDecals::IsAvailable();
}

#ifdef DEVBENCH_BRIDGE_ENABLED
json TerrainTessellation::GetStatus() const
{
	const auto& data = *runtime;
	const auto cache = data.cache.GetStatus();
	const auto decals = TerrainTessellationDecals::GetStatus();
	const auto resourceFailure = ResourceFailure(cache, decals);
	const auto recovery = GetRecoveryStatus();
	const std::lock_guard lock(data.statusMutex);
	return { { "available", loaded && data.ready.load(std::memory_order_acquire) && !data.failed.load(std::memory_order_acquire) && resourceFailure.empty() },
		{ "appliedSettings", data.published }, { "failure", data.failure.empty() ? std::string(resourceFailure) : data.failure },
		{ "cachedQuads", cache.cachedQuads }, { "readyQuads", cache.readyQuads }, { "rejectedQuads", cache.rejectedQuads },
		{ "cacheFailed", cache.failed }, { "deviceRemoved", cache.deviceRemoved },
		{ "retryAvailable", recovery.retryAvailable }, { "retryPending", recovery.retryPending }, { "restartRequired", recovery.restartRequired },
		{ "warmingShaders", data.warming.load(std::memory_order_relaxed) },
		{ "decals", { { "installed", decals.installed }, { "failed", decals.failed }, { "trackedDecals", decals.trackedDecals }, { "protectedQuads", decals.protectedQuads }, { "associations", decals.associations } } },
		{ "drawCount", data.drawCount.load(std::memory_order_relaxed) }, { "fallbackCount", data.fallbackCount.load(std::memory_order_relaxed) },
		{ "shaderVariants", data.pipelineCount.load(std::memory_order_relaxed) } };
}
#endif
