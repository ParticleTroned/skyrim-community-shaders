// Adapted from Faster Shadows (Skyrim), Copyright (c) 2026 Asciimov, MIT.
// See package/SKSE/Plugins/CommunityShaders/Licenses/FasterShadows/.
#include "SunShadowReuse.h"
#include "Globals.h"
#include "State.h"
#include "SunShadowReusePolicy.h"
#include "Utils/UI.h"
#include "Utils/VirtualFunctionHook.h"
#include <RE/B/BSShadowDirectionalLight.h>
#include <algorithm>
#include <atomic>
#include <cstring>
#include <string_view>
#include <type_traits>
#include <utility>
#include <winrt/base.h>

namespace LightLimitFixDetail::SunShadowReuse
{
	namespace
	{
		using Light = RE::BSShadowLight;
		using Target = RE::RENDER_TARGET_DEPTHSTENCIL;
		using RenderFunction = void (*)(Light*, void*, std::uint32_t*, std::uint32_t);
		using CopyFunction = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11Resource*, UINT, UINT, UINT, UINT, ID3D11Resource*, UINT, const D3D11_BOX*);
		constexpr std::size_t CopySubresourceRegionSlot = 46;
		RenderFunction renderOriginal = nullptr;
		CopyFunction copyOriginal = nullptr;
		std::atomic_bool installed{ false }, drawHooksReady{ false }, copyHookReady{ false }, suspended{ false };
		std::atomic<std::uint64_t> request{ 1 };
		std::atomic<DWORD> ownerThread{ 0 };
		std::string failure;
#ifdef DEVBENCH_BRIDGE_ENABLED
		std::atomic_uint64_t mapsReused{ 0 }, eyeCopiesSkipped{ 0 };
#endif

		struct CameraState
		{
			RE::NiTransform local{}, world{};
			std::array<float, 16> worldToCamera{};
			RE::NiCamera::RUNTIME_DATA2 projection{};
			std::array<RE::NiFrustum, 2> eyeFrusta{};
			std::array<RE::NiPoint3, 2> eyePositions{};
			std::array<RE::NiMatrix3, 2> eyeRotations{};
			std::array<const void*, 3> arrays{};
			std::array<std::uint32_t, 3> sizes{};
			bool Save(const RE::NiCamera& camera)
			{
				if (globals::game::isVR) {
					const auto& vr = camera.GetVRRuntimeData();
					sizes = { vr.eyeFrustums.size(), vr.eyePositions.size(), vr.eyeRotations.size() };
					arrays = { vr.eyeFrustums.data(), vr.eyePositions.data(), vr.eyeRotations.data() };
					if (!sizes[0] || sizes[0] > 2 || sizes[1] > 2 || sizes[2] > 2 || !arrays[0] || (sizes[1] && !arrays[1]) || (sizes[2] && !arrays[2]))
						return false;
					std::copy_n(vr.eyeFrustums.data(), sizes[0], eyeFrusta.data());
					std::copy_n(vr.eyePositions.data(), sizes[1], eyePositions.data());
					std::copy_n(vr.eyeRotations.data(), sizes[2], eyeRotations.data());
				}
				local = camera.local;
				world = camera.world;
				projection = camera.GetRuntimeData2();
				const auto& matrix = globals::game::isVR ? camera.GetVRRuntimeData().worldToCam : camera.GetRuntimeData().worldToCam;
				std::memcpy(worldToCamera.data(), matrix, sizeof(matrix));
				return true;
			}
			void Restore(RE::NiCamera& camera) const
			{
				if (globals::game::isVR) {
					auto& vr = camera.GetVRRuntimeData();
					std::copy_n(eyeFrusta.data(), sizes[0], vr.eyeFrustums.data());
					std::copy_n(eyePositions.data(), sizes[1], vr.eyePositions.data());
					std::copy_n(eyeRotations.data(), sizes[2], vr.eyeRotations.data());
				}
				camera.local = local;
				camera.world = world;
				camera.GetRuntimeData2() = projection;
				auto& matrix = globals::game::isVR ? camera.GetVRRuntimeData().worldToCam : camera.GetRuntimeData().worldToCam;
				std::memcpy(matrix, worldToCamera.data(), sizeof(matrix));
			}
			bool MatchesStorage(const RE::NiCamera& camera) const
			{
				if (!globals::game::isVR)
					return true;
				const auto& vr = camera.GetVRRuntimeData();
				return sizes == std::array<std::uint32_t, 3>{ vr.eyeFrustums.size(), vr.eyePositions.size(), vr.eyeRotations.size() } &&
				       arrays == std::array<const void*, 3>{ vr.eyeFrustums.data(), vr.eyePositions.data(), vr.eyeRotations.data() };
			}
		};
		bool IsCamera(const RE::NiCamera* camera)
		{
			if (!camera)
				return false;
			static const auto cameraTable = RE::VTABLE_NiCamera[0].address();
			static const auto cubeCameraTable = RE::VTABLE_BSCubeMapCamera[0].address();
			const auto table = *reinterpret_cast<const std::uintptr_t*>(camera);
			return table == cameraTable || table == cubeCameraTable;
		}
		bool SnapshotCamera(const RE::NiCamera* camera, CameraState& snapshot) noexcept
		{
			// Match the native camera guard before inspecting storage that can retire during a load.
			__try {
				return IsCamera(camera) && snapshot.Save(*camera);
			} __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION || GetExceptionCode() == EXCEPTION_IN_PAGE_ERROR ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
				return false;
			}
		}
		bool RestoreCamera(RE::NiCamera* camera, const CameraState& snapshot) noexcept
		{
			// Recheck late-use storage before writes; loading can retire an earlier valid camera.
			__try {
				if (!IsCamera(camera) || !snapshot.MatchesStorage(*camera))
					return false;
				snapshot.Restore(*camera);
				return true;
			} __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION || GetExceptionCode() == EXCEPTION_IN_PAGE_ERROR ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
				return false;
			}
		}
		struct MapState
		{
			REX::W32::XMFLOAT4X4 transform{};
			RE::NiFrustumPlanes planes{};
			std::uint32_t unitsPerTexel = 0;
			RE::NiRect<std::int32_t> port{};
			template <class Descriptor>
			void Save(const Descriptor& d)
			{
				transform = d.lightTransform;
				planes = d.clipPlanes;
				unitsPerTexel = d.unitsPerTexel;
				port = d.port;
			}
			template <class Descriptor>
			void Restore(Descriptor& d) const
			{
				d.lightTransform = transform;
				d.clipPlanes = planes;
				d.unitsPerTexel = unitsPerTexel;
				d.port = port;
			}
		};
		struct History
		{
			View drawn{}, current{};
			CameraView shadow{};
			std::array<CameraState, 2> cameras{};
			std::array<MapState, 2> maps{};
			std::array<winrt::com_ptr<ID3D11Texture2D>, 2> textures{};
			std::uintptr_t gatheredLight = 0;
			std::uint32_t gatheredFrame = 0, planFrame = 0, lastFrame = 0, volumetricFrame = 0, renderedMask = 0;
			std::uint64_t gatherSerial = 0, plannedGather = 0;
			std::uint64_t configuration = 0, lastTime = 0;
			bool valid = false, volumetricValid = false, keep = false, planned = false;
			void Forget()
			{
				valid = volumetricValid = keep = planned = false;
				textures = {};
			}
		};
		thread_local History history;

		bool Available() { return installed.load() && drawHooksReady.load() && (!globals::game::isVR || copyHookReady.load()) && !suspended.load(); }
		std::string_view UnavailableReason()
		{
			if (!failure.empty())
				return failure;
			if (suspended.load())
				return "Sun shadow reuse is suspended after a thread change; restart to retry.";
			if (!installed.load() || !drawHooksReady.load())
				return "Sun shadow reuse requires all native collection and draw hooks.";
			if (globals::game::isVR && !copyHookReady.load())
				return "Sun shadow reuse requires the VR eye-copy guard.";
			return {};
		}
		bool OwnThread()
		{
			const auto thread = GetCurrentThreadId();
			auto owner = ownerThread.load(std::memory_order_relaxed);
			if (!owner) {
				ownerThread.compare_exchange_strong(owner, thread, std::memory_order_relaxed);
				if (!owner)
					owner = thread;
			}
			if (owner != thread) {
				if (!suspended.exchange(true))
					logger::warn("[LightLimitFix] Sun shadow reuse suspended: collection and rendering changed threads");
				return false;
			}
			return !suspended.load();
		}
		ID3D11Texture2D* Texture(unsigned map)
		{
			if (!globals::game::renderer)
				return nullptr;
			const auto target = map == 0 ? Target::kSHADOWMAPS_ESRAM : Target::kVOLUMETRIC_LIGHTING_SHADOWMAPS_ESRAM;
			return REX::W32::AsReal(globals::game::renderer->GetDepthStencilData().depthStencils[target].texture);
		}
		CameraView CaptureView(const CameraState& camera)
		{
			CameraView result;
			result.position = { camera.world.translate.x, camera.world.translate.y, camera.world.translate.z };
			std::memcpy(result.rotation.data(), camera.world.rotate.entry, sizeof(result.rotation));
			const auto& f = camera.projection.viewFrustum;
			result.frustum = { f.fLeft, f.fRight, f.fTop, f.fBottom, f.fNear, f.fFar };
			result.orthographic = f.bOrtho;
			return result;
		}
		void SetFrustum(CameraView& view, const RE::NiFrustum& f)
		{
			view.frustum = { f.fLeft, f.fRight, f.fTop, f.fBottom, f.fNear, f.fFar };
			view.orthographic = f.bOrtho;
		}
		template <class Descriptor>
		std::array<RE::NiCamera*, 2> Cameras(Descriptor& d)
		{
			if constexpr (std::is_same_v<Descriptor, Light::ShadowmapDescriptorVR>)
				return { d.camera[0].get(), d.camera[1].get() };
			else
				return { d.camera.get(), nullptr };
		}
		template <class Descriptor>
		View BuildView(RE::BSShadowDirectionalLight& light, Descriptor& d, unsigned count, std::uint32_t frame, const CameraState& shadowState)
		{
			View result;
			const auto& sun = light.GetShadowDirectionalLightRuntimeData();
			const auto* viewCamera = RE::Main::WorldRootCamera();
			const auto* player = RE::PlayerCharacter::GetSingleton();
			CameraState viewState;
			if (!SnapshotCamera(viewCamera, viewState) || !player || !globals::game::smState || count < 2 || count > MaximumCascades)
				return result;
			result.viewCamera = reinterpret_cast<std::uintptr_t>(viewCamera);
			result.camera = CaptureView(viewState);
			result.stereo = globals::game::isVR;
			if (result.stereo) {
				if (viewState.sizes != std::array<std::uint32_t, 3>{ 2, 2, 2 })
					return {};
				for (unsigned eye = 0; eye < 2; ++eye) {
					auto& view = eye ? result.secondEye : result.camera;
					const auto& position = viewState.eyePositions[eye];
					view.position = { position.x, position.y, position.z };
					std::memcpy(view.rotation.data(), viewState.eyeRotations[eye].entry, sizeof(view.rotation));
					SetFrustum(view, viewState.eyeFrusta[eye]);
				}
			}
			result.light = reinterpret_cast<std::uintptr_t>(&light);
			result.cell = reinterpret_cast<std::uintptr_t>(player->GetParentCell());
			result.scene = reinterpret_cast<std::uintptr_t>(globals::game::smState->shadowSceneNode[0]);
			const auto cameras = Cameras(d);
			for (unsigned i = 0; i < cameras.size(); ++i)
				result.cameras[i] = reinterpret_cast<std::uintptr_t>(cameras[i]);
			if constexpr (std::is_same_v<Descriptor, Light::ShadowmapDescriptorVR>) {
				for (unsigned i = 0; i < result.accumulators.size(); ++i)
					result.accumulators[i] = reinterpret_cast<std::uintptr_t>(d.shaderAccumulator[i].get());
				if (!cameras[1] || !result.accumulators[1])
					return {};
			} else {
				result.accumulators[0] = reinterpret_cast<std::uintptr_t>(d.shaderAccumulator.get());
			}
			if (cameras[0]) {
				const auto& rotation = shadowState.world.rotate.entry;
				result.sun = { rotation[0][0], rotation[1][0], rotation[2][0] };
			}
			result.frame = frame;
			result.count = count;
			result.slice = d.shadowmapIndex;
			result.target = static_cast<std::uint32_t>(d.renderTarget);
			static const auto* shadowDistance = RE::GetINISetting("fShadowDistance:Display");
			const float distance = shadowDistance ? shadowDistance->GetFloat() : 0;
			// Reuse is limited to the engine's three stored split pairs.
			result.splitStart = sun.startSplitDistances[count - 1];
			result.splitEnd = sun.endSplitDistances[count - 1];
			if (IsFinite(distance) && distance > result.splitEnd)
				result.splitEnd = distance;
			return result;
		}

		struct GatherHook
		{
			static void thunk(Light* light, void* descriptor, std::uint32_t* count, void* frustum, std::uint32_t index)
			{
				func(light, descriptor, count, frustum, index);
				if ((request.load(std::memory_order_acquire) & 255) > 1 && Available() && light && index == light->shadowMapCount + 10 && OwnThread() && globals::state) {
					history.gatheredLight = reinterpret_cast<std::uintptr_t>(light);
					history.gatheredFrame = globals::state->frameCountAtomic.load(std::memory_order_relaxed);
					++history.gatherSerial;
				}
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};
		void STDMETHODCALLTYPE CopyRegion(ID3D11DeviceContext* context, ID3D11Resource* destination, UINT subresource, UINT x, UINT y, UINT z,
			ID3D11Resource* source, UINT sourceSubresource, const D3D11_BOX* box)
		{
			if (RetainCopyDestination(destination, subresource)) {
#ifdef DEVBENCH_BRIDGE_ENABLED
				eyeCopiesSkipped.fetch_add(1, std::memory_order_relaxed);
#endif
				return;
			}
			copyOriginal(context, destination, subresource, x, y, z, source, sourceSubresource, box);
		}
		template <class Descriptor>
		void RenderFar(Light* light, Descriptor& d, unsigned count, std::uint32_t* renderedCount, std::uint32_t flags, std::uint64_t configuration)
		{
			const unsigned map = (flags & 0x100) ? 1u : 0u;
			const auto frame = globals::state->frameCountAtomic.load(std::memory_order_relaxed);
			const auto now = GetTickCount64();
			const auto cameras = Cameras(d);
			std::array<CameraState, 2> currentCameras;
			for (unsigned i = 0; i < (globals::game::isVR ? 2u : 1u); ++i) {
				if (!SnapshotCamera(cameras[i], currentCameras[i])) {
					history.Forget();
					return renderOriginal(light, &d, renderedCount, flags);
				}
				if (history.valid && (history.cameras[i].arrays != currentCameras[i].arrays || history.cameras[i].sizes != currentCameras[i].sizes))
					history.Forget();
			}
			if (history.planFrame == frame && ((history.renderedMask & (1u << map)) || history.plannedGather != history.gatherSerial)) {
				history.Forget();
				return renderOriginal(light, &d, renderedCount, flags);
			}
			const auto current = BuildView(*static_cast<RE::BSShadowDirectionalLight*>(light), d, count, frame, currentCameras[0]);
			if (!history.planned || history.planFrame != frame) {
				if (history.configuration != configuration || frame != history.lastFrame + 1 || now - history.lastTime > 250)
					history.Forget();
				history.configuration = configuration;
				history.current = current;
				history.keep = history.valid && history.gatheredLight == reinterpret_cast<std::uintptr_t>(light) && history.gatheredFrame == frame &&
				               CanReuse(history.drawn, history.current, history.shadow, static_cast<int>(configuration & 255)) &&
				               Texture(0) == history.textures[0].get() && (!map || (history.volumetricValid && Texture(1) == history.textures[1].get()));
				history.planFrame = history.lastFrame = frame;
				history.plannedGather = history.gatherSerial;
				history.renderedMask = 0;
				history.lastTime = now;
				history.planned = true;
			}
			history.renderedMask |= 1u << map;
			if (!SameReceivers(history.current, current) ||
				history.configuration != configuration || (history.keep && (Texture(map) != history.textures[map].get() || (map && !history.volumetricValid)))) {
				history.Forget();
				return renderOriginal(light, &d, renderedCount, flags);
			}
			const auto before = renderedCount ? *renderedCount : 0;
			if (history.keep) {
				for (unsigned i = 0; i < (globals::game::isVR ? 2u : 1u); ++i) {
					if (!RestoreCamera(cameras[i], history.cameras[i])) {
						for (unsigned restored = 0; restored < i; ++restored)
							if (!RestoreCamera(cameras[restored], currentCameras[restored]))
								break;
						history.Forget();
						return renderOriginal(light, &d, renderedCount, flags);
					}
				}
				{
					const DrainScope drain{ d.clearRenderTarget, history.textures[map].get(), d.shadowmapIndex };
					renderOriginal(light, &d, renderedCount, flags);
				}
				history.maps[map].Restore(d);
				if (!renderedCount || *renderedCount != before + 1) {
					history.Forget();
					return;
				}
#ifdef DEVBENCH_BRIDGE_ENABLED
				mapsReused.fetch_add(1, std::memory_order_relaxed);
#endif
				return;
			}
			history.valid = history.volumetricValid = false;
			renderOriginal(light, &d, renderedCount, flags);
			if (!renderedCount || *renderedCount != before + 1 || !Valid(history.current) || history.gatheredFrame != frame ||
				history.gatheredLight != reinterpret_cast<std::uintptr_t>(light) || !Texture(map)) {
				history.Forget();
				return;
			}
			for (unsigned i = 0; i < (globals::game::isVR ? 2u : 1u); ++i) {
				if (!SnapshotCamera(cameras[i], currentCameras[i])) {
					history.Forget();
					return;
				}
			}
			history.maps[map].Save(d);
			history.textures[map].copy_from(Texture(map));
			if (map) {
				history.volumetricFrame = frame;
				return;
			}
			history.cameras = currentCameras;
			history.shadow = CaptureView(history.cameras[0]);
			if (globals::game::isVR)
				SetFrustum(history.shadow, history.cameras[0].eyeFrusta[0]);
			history.drawn = history.current;
			history.valid = true;
			history.volumetricValid = history.volumetricFrame == frame;
		}
		template <class Descriptor>
		void RenderDescriptor(Light* light, Descriptor* d, std::uint32_t* count, std::uint32_t flags)
		{
			if (!light || !d || (d->renderTarget != Target::kSHADOWMAPS_ESRAM && d->renderTarget != Target::kVOLUMETRIC_LIGHTING_SHADOWMAPS_ESRAM))
				return renderOriginal(light, d, count, flags);
			const auto configuration = request.load(std::memory_order_acquire);
			if ((configuration & 255) <= 1 || !Available() || !globals::state) {
				if (history.valid || history.volumetricValid || history.planned)
					history.Forget();
				return renderOriginal(light, d, count, flags);
			}
			if (!OwnThread())
				return renderOriginal(light, d, count, flags);
			auto* scene = globals::game::smState ? globals::game::smState->shadowSceneNode[0] : nullptr;
			if (!scene || light != scene->GetRuntimeData().sunShadowDirLight) {
				history.Forget();
				return renderOriginal(light, d, count, flags);
			}
			auto& descriptors = [&]() -> auto& {
				if constexpr (std::is_same_v<Descriptor, Light::ShadowmapDescriptorVR>)
					return light->GetVRRuntimeData().shadowmapDescriptors;
				else
					return light->GetRuntimeData().shadowmapDescriptors;
			}();
			const auto size = descriptors.size();
			if (size < 2 || size > MaximumCascades || light->shadowMapCount != size || d->shadowmapIndex >= size || d != &descriptors[d->shadowmapIndex]) {
				history.Forget();
				return renderOriginal(light, d, count, flags);
			}
			if (d->shadowmapIndex != size - 1)
				return renderOriginal(light, d, count, flags);
			RenderFar(light, *d, size, count, flags, configuration);
		}
		void Render(Light* light, void* descriptor, std::uint32_t* count, std::uint32_t flags)
		{
			if (globals::game::isVR)
				RenderDescriptor(light, static_cast<Light::ShadowmapDescriptorVR*>(descriptor), count, flags);
			else
				RenderDescriptor(light, static_cast<Light::ShadowmapDescriptor*>(descriptor), count, flags);
		}
	}

	void NotifyDrawHooksInstalled() { drawHooksReady.store(true); }
	void SetupResources()
	{
		request.fetch_add(256, std::memory_order_release);
		if (!installed.load() || !globals::game::isVR || !globals::d3d::context)
			return;
		const auto result = Util::InstallVirtualFunctionHook(globals::d3d::context, CopySubresourceRegionSlot, reinterpret_cast<void**>(&copyOriginal), reinterpret_cast<void*>(&CopyRegion));
		copyHookReady.store(result.error == NO_ERROR);
		if (result.error != NO_ERROR)
			logger::warn("[LightLimitFix] Sun shadow reuse copy guard unavailable ({})", result.error);
	}
	void Install()
	{
		if (installed.load() || !failure.empty())
			return;
		if (GetModuleHandleW(L"SPS.dll") || GetModuleHandleW(L"FasterShadows.dll")) {
			failure = "Another shadow-cache plugin is loaded; its shadow hooks retain control.";
			return;
		}
		try {
			const auto table = RE::VTABLE_BSShadowDirectionalLight[0].address();
			const auto accumulate = globals::game::isVR ? reinterpret_cast<const std::uintptr_t*>(table)[9] : REL::RelocationID(101494, 108488).address();
			const auto site = accumulate + REL::Relocate(0xB2, 0xA8, 0x140);
			if (*reinterpret_cast<const std::uint8_t*>(site) != 0xE8)
				throw std::runtime_error("Unrecognized sun-cascade collection call");
			const auto target = site + 5 + *reinterpret_cast<const std::int32_t*>(site + 1);
			if (target != REL::RelocationID(100818, 107602).address())
				throw std::runtime_error("Sun-cascade collection call already replaced");
			const auto result = Util::InstallDetour(REL::RelocationID(100820, 107604).address(), reinterpret_cast<void**>(&renderOriginal), reinterpret_cast<void*>(&Render));
			if (result.error != NO_ERROR)
				throw std::runtime_error(std::format("Shadow map render hook failed ({})", result.error));
			stl::write_thunk_call<GatherHook>(site);
			installed.store(true);
			SetupResources();
		} catch (const std::exception& error) {
			failure = error.what();
			logger::warn("[LightLimitFix] Sun shadow reuse unavailable: {}", failure);
		}
	}
	void Update(int interval, bool enabled)
	{
		const auto effective = enabled && interval >= 1 && interval <= MaximumInterval && globals::state && !globals::state->IsSaveLoadSafeModeActive() &&
		                               !(globals::game::ui && globals::game::ui->GameIsPaused()) ?
		                           static_cast<unsigned>(interval) :
		                           1u;
		auto old = request.load(std::memory_order_relaxed);
		while ((old & 255) != effective && !request.compare_exchange_weak(old, ((old & ~255ull) + 256) | effective, std::memory_order_release)) {}
	}
	void DrawSettings(int& interval)
	{
		const auto disabled = Util::DisableGuard(!Available());
		Util::Widgets::SliderInt("Distant sun redraw interval", &interval, 1, MaximumInterval, "%d frames", ImGuiSliderFlags_AlwaysClamp);
		Util::AddTooltip("Reuse the farthest sun-shadow map for up to this frame interval with two or three cascades. 1 draws every frame. Camera movement, sunlight and scene changes refresh it sooner. Moving distant shadows can lag between refreshes. Based on Asciimov's Faster Shadows.");
		const auto reason = UnavailableReason();
		if (!reason.empty())
			ImGui::TextWrapped("%s", reason.data());
	}
	nlohmann::json Status()
	{
		const bool available = Available();
		nlohmann::json result{ { "available", available }, { "active", available && (request.load() & 255) > 1 }, { "suspended", suspended.load() }, { "error", UnavailableReason() } };
#ifdef DEVBENCH_BRIDGE_ENABLED
		result["mapsReused"] = mapsReused.load();
		result["eyeCopiesSkipped"] = eyeCopiesSkipped.load();
#endif
		return result;
	}
}
