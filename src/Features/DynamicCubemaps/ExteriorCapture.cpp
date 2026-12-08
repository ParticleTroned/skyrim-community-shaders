#include "ExteriorCapture.h"

#include "Features/CloudShadows.h"
#include "Features/DynamicCubemaps.h"
#include "Features/IBL.h"
#include "Globals.h"
#include "GpuPass.h"
#include "RE/T/TESWaterReflections.h"
#include "RE/T/TESWaterSystem.h"
#include "ShaderCache.h"
#include "State.h"

#include <atomic>
#include <cmath>
#include <memory>
#ifdef DEVBENCH_BRIDGE_ENABLED
#	include <mutex>
#endif

namespace
{
	constexpr unsigned int kAllFaces = 63;
	constexpr float kRefreshSeconds = 1.0f;
	constexpr float kRelocationDistance = 4096.0f;
	std::atomic_bool resetRequested{ false };

	struct CaptureState
	{
		RE::NiPointer<RE::TESWaterReflections> reflection;
		ReflectionFaceSchedule schedule;
		ExteriorCapture::Render render = nullptr;
		const RE::TESObjectCELL* interior = nullptr;
		const RE::TESWorldSpace* world = nullptr;
		const RE::TESObjectCELL* captureCell = nullptr;
		const void* target = nullptr;
		RE::NiPoint3 origin{};
		std::optional<std::uint32_t> lastRenderedFrame;
		std::optional<std::uint32_t> lastNativeFrame;
		std::optional<std::uint32_t> lastFallbackFrame;
		std::optional<std::uint32_t> lastClearFrame;
		unsigned int faces = 0;
		float nextRefresh = 0.0f;
		bool complete = false;
		bool updating = false;
		bool initialized = false;
		bool clearPending = true;
		bool allocationFailed = false;
#ifdef DEVBENCH_BRIDGE_ENABLED
		std::uint64_t renderedFaces = 0;
		std::uint64_t completedCubes = 0;
#endif
	};

	CaptureState& Capture()
	{
		// The single native capture lives for the session; CRT teardown cannot call engine allocators.
		static auto* capture = new CaptureState;
		return *capture;
	}

#ifdef DEVBENCH_BRIDGE_ENABLED
	std::mutex diagnosticsMutex;
	json diagnostics;
	void PublishDiagnostics(const char* reason)
	{
		const auto& capture = Capture();
		json snapshot = {
			{ "reason", reason }, { "valid", capture.complete }, { "faceMask", capture.faces },
			{ "objectAllocated", capture.reflection != nullptr }, { "nextRefreshSeconds", capture.nextRefresh },
			{ "renderedFaces", capture.renderedFaces }, { "completedCubes", capture.completedCubes },
			{ "frame", globals::state ? globals::state->frameCount : 0 },
			{ "lastFallbackFrame", capture.lastFallbackFrame ? json(*capture.lastFallbackFrame) : json(nullptr) }
		};
		std::scoped_lock lock(diagnosticsMutex);
		diagnostics = std::move(snapshot);
	}
#endif

	void InvalidateCapture()
	{
		auto& capture = Capture();
		if (capture.complete || capture.faces != 0) {
			auto& cubemaps = globals::features::dynamicCubemaps;
			cubemaps.resetCapture[1] = true;
			cubemaps.cubemapValid[1] = false;
			cubemaps.MarkCubemapRefreshHighPriority();
			globals::features::cloudShadows.ResetRuntimeStateAfterGameLoad();
		}
		capture.complete = false;
		capture.faces = 0;
		capture.nextRefresh = 0.0f;
		capture.captureCell = nullptr;
		capture.schedule = {};
		capture.lastRenderedFrame.reset();
	}

	bool HasConsumer()
	{
		const auto& clouds = globals::features::cloudShadows;
		return globals::features::dynamicCubemaps.loaded || globals::features::ibl.IsRuntimeEnabled() ||
		       (clouds.loaded && clouds.settings.Enabled);
	}

	bool IsExteriorReady()
	{
		const auto* state = globals::state;
		const auto* sky = globals::game::sky;
		const auto* tes = globals::game::tes;
		return state && sky && tes && globals::game::renderer && globals::d3d::context &&
		       sky->mode.get() == RE::Sky::Mode::kFull && !tes->interiorCell &&
		       !state->IsMainOrLoadingMenuOpen() && !state->isMapMenuOpen && !state->IsSaveLoadSafeModeActive() &&
		       globals::shaderCache && globals::shaderCache->IsEnabled() && HasConsumer();
	}

	bool ClearNativeFaces()
	{
		auto* renderer = globals::game::renderer;
		auto* context = globals::d3d::context;
		if (!renderer || !context || !globals::state)
			return false;
		if (Capture().lastClearFrame == globals::state->frameCount)
			return true;
		const auto& target = renderer->GetRendererData().cubemapRenderTargets[RE::RENDER_TARGETS_CUBEMAP::kREFLECTIONS];
		if (!target.texture || !target.SRV)
			return false;
		for (auto* view : target.cubeSideRTV)
			if (!view)
				return false;
		CS_GPU_PASS("DynamicCubemaps::ClearNativeCapture");
		const float black[4]{};
		for (auto* view : target.cubeSideRTV)
			context->ClearRenderTargetView(REX::W32::AsReal(view), black);
		Capture().lastClearFrame = globals::state->frameCount;
		return true;
	}

	RE::NiPointer<RE::TESWaterReflections> CreateReflection()
	{
		// Relocations are immutable after module load; validate before starting native lifetime.
		if (!RE::TESWaterReflections::VTABLE[0].address())
			return {};
		auto* reflection = RE::malloc<RE::TESWaterReflections>();
		if (!reflection)
			return {};
		std::construct_at(reflection);
		// Virtual calls must use this runtime's native reflection interface.
		stl::emplace_vtable(reflection);
		reflection->flags.set(RE::TESWaterReflections::Flags::kDynamicCubemap);
		for (std::uint32_t side = 0; side < std::size(reflection->cubeMapSides); ++side)
			reflection->cubeMapSides[side] = { side, 0.0f };
		return RE::NiPointer<RE::TESWaterReflections>{ reflection };
	}

	void Emit(RE::NiAVObject* camera, const ExteriorCapture::Draw& draw, ExteriorCapture::Render render, bool fallback)
	{
		render(camera, draw);
		const auto mask = static_cast<unsigned int>(draw.faceMask) & kAllFaces;
		if (!mask)
			return;
		auto& capture = Capture();
		capture.lastRenderedFrame = globals::state->frameCount;
		if (fallback) {
			capture.lastFallbackFrame = globals::state->frameCount;
			capture.faces |= mask;
#ifdef DEVBENCH_BRIDGE_ENABLED
			capture.renderedFaces += std::popcount(mask);
#endif
		} else {
			capture.lastNativeFrame = globals::state->frameCount;
		}
	}
}

void ExteriorCapture::RequestReset()
{
	resetRequested.store(true, std::memory_order_release);
}

bool ExteriorCapture::HasCapture()
{
	return Capture().complete && !resetRequested.load(std::memory_order_acquire) && IsExteriorReady();
}

bool ExteriorCapture::RenderedFallback(std::uint32_t frame)
{
	return Capture().lastFallbackFrame == frame && Capture().lastNativeFrame != frame;
}

void ExteriorCapture::BeforeWater()
{
	auto* tes = globals::game::tes;
	auto* renderer = globals::game::renderer;
	if (!tes || !renderer || !globals::d3d::context)
		return;
	auto& capture = Capture();
	const auto* interior = tes->interiorCell;
	const auto* world = interior ? nullptr : tes->GetRuntimeData2().worldSpace;
	const auto& target = renderer->GetRendererData().cubemapRenderTargets[RE::RENDER_TARGETS_CUBEMAP::kREFLECTIONS];
	const bool changed = !capture.initialized || capture.interior != interior || capture.world != world || capture.target != target.texture;
	const bool reset = resetRequested.exchange(false, std::memory_order_acq_rel);
	if (changed || reset) {
		InvalidateCapture();
		globals::features::cloudShadows.ResetRuntimeStateAfterGameLoad();
		capture.clearPending = true;
		capture.lastClearFrame.reset();
	}
	if (!IsExteriorReady()) {
		if (capture.captureCell || capture.complete || capture.faces)
			InvalidateCapture();
		// Map cameras share the target; their artwork cannot become outdoor lighting on close.
		if (globals::state && (globals::state->isMapMenuOpen || globals::state->IsMainOrLoadingMenuOpen() || globals::state->IsWorldLoadTransitionActive())) {
			capture.clearPending = true;
			return;
		}
	}
	if (capture.clearPending && ClearNativeFaces()) {
		capture.clearPending = false;
		capture.interior = interior;
		capture.world = world;
		capture.target = target.texture;
		capture.initialized = true;
	}
}

void ExteriorCapture::AfterWater()
{
#ifdef DEVBENCH_BRIDGE_ENABLED
	const char* reason = "unavailable";
	const SKSE::stl::scope_exit publish([&] { PublishDiagnostics(reason); });
#endif
	if (!IsExteriorReady() || resetRequested.load(std::memory_order_acquire))
		return;
	auto& capture = Capture();
	const auto* state = globals::state;
	const auto* ui = globals::game::ui;
	auto* player = globals::game::player;
	auto* water = globals::game::waterSystem;
	const auto* cell = player ? player->GetParentCell() : nullptr;
	if (!ui || ui->GameIsPaused() || !cell || cell->IsInteriorCell() || !water || capture.clearPending)
		return;
	const auto* renderer = globals::game::renderer;
	if (!renderer || !renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kCUBEMAP_REFLECTIONS].views[0]) {
		InvalidateCapture();
		capture.clearPending = true;
		return;
	}
	if (capture.lastRenderedFrame == state->frameCount) {
#ifdef DEVBENCH_BRIDGE_ENABLED
		reason = "native_capture";
#endif
		return;
	}
	const auto origin = player->GetPosition();
	const float now = state->timer;
	if (!std::isfinite(now) || !std::isfinite(origin.x) || !std::isfinite(origin.y) || !std::isfinite(origin.z))
		return;
	if (capture.captureCell != cell || capture.origin.GetSquaredDistance(origin) > kRelocationDistance * kRelocationDistance) {
		InvalidateCapture();
		if (!ClearNativeFaces()) {
			capture.clearPending = true;
			return;
		}
		globals::features::cloudShadows.ResetRuntimeStateAfterGameLoad();
		capture.captureCell = cell;
		capture.origin = origin;
	}
	if (now < capture.nextRefresh) {
#ifdef DEVBENCH_BRIDGE_ENABLED
		reason = "scheduled_pause";
#endif
		return;
	}
	if (!capture.reflection) {
		capture.reflection = CreateReflection();
		if (!capture.reflection) {
			if (!capture.allocationFailed)
				logger::error("Outdoor reflection allocation failed; retrying after cooldown");
			capture.allocationFailed = true;
			capture.nextRefresh = now + kRefreshSeconds;
			return;
		}
		capture.allocationFailed = false;
	}
	RE::BSSpinLockGuard lock(water->lock);
	capture.updating = true;
	capture.render = nullptr;
	const SKSE::stl::scope_exit endUpdate([&] { capture.updating = false; capture.render = nullptr; });
	const auto previousFaces = capture.faces;
	{
		CS_GPU_PASS("DynamicCubemaps::ExteriorCapture");
		capture.reflection->UpdateActor();
		if (capture.render)
			capture.schedule.Finish([&](const Draw& draw) { Emit(capture.reflection->cubeMapCamera.get(), draw, capture.render, true); });
	}
	const bool madeProgress = capture.lastFallbackFrame == state->frameCount && capture.faces != previousFaces;
	if (!madeProgress) {
		// A failed refresh is a real capture gap, unlike a deliberate cooldown.
		if (capture.complete || capture.faces) {
			InvalidateCapture();
			capture.clearPending = !ClearNativeFaces();
			capture.captureCell = cell;
			capture.origin = origin;
		}
		capture.nextRefresh = now + kRefreshSeconds;
	} else if (capture.faces == kAllFaces) {
		if (!capture.complete) {
			globals::features::dynamicCubemaps.resetCapture[1] = true;
			globals::features::dynamicCubemaps.MarkCubemapRefreshHighPriority();
		}
		capture.complete = true;
		capture.faces = 0;
		capture.nextRefresh = now + kRefreshSeconds;
#ifdef DEVBENCH_BRIDGE_ENABLED
		++capture.completedCubes;
#endif
	}
#ifdef DEVBENCH_BRIDGE_ENABLED
	reason = madeProgress ? "captured" : "engine_deferred";
#endif
}

void ExteriorCapture::RenderCubemap(RE::NiAVObject* camera, const Draw& draw, Render render)
{
	auto& capture = Capture();
	if (capture.updating && capture.reflection && capture.reflection->cubeMapCamera.get() == camera) {
		capture.render = render;
		capture.schedule.Submit(draw, [&](const Draw& scheduled) { Emit(camera, scheduled, render, true); });
	} else {
		Emit(camera, draw, render, false);
	}
}

#ifdef DEVBENCH_BRIDGE_ENABLED
json ExteriorCapture::GetDiagnostics()
{
	std::scoped_lock lock(diagnosticsMutex);
	return diagnostics;
}
#endif
