#include "Features/Upscaling/VRLoadingStatusPolicy.h"
#include "Features/VR/SubmitViewport.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <imgui.h>
#include <iostream>
#include <limits>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <vector>

namespace vr
{
	enum EVREye
	{
		Eye_Left,
		Eye_Right
	};
	struct VRTextureBounds_t
	{
		float uMin{}, vMin{}, uMax{ 1 }, vMax{ 1 };
	};
}
struct ID3D11Device
{};
struct ID3D11UnorderedAccessView
{};
struct ID3D11DeviceContext1
{};
struct ID3DDeviceContextState
{};
struct D3D11_TEXTURE2D_DESC
{
	unsigned Width = 200, Height = 100, ArraySize = 1, BindFlags = 0x20;
};
constexpr unsigned D3D11_BIND_RENDER_TARGET = 0x20;
namespace winrt
{
	template <class T>
	struct com_ptr
	{
		T* value{};
		T** put() { return &value; }
		T* get() const { return value; }
	};
}
namespace globals
{
	namespace d3d
	{
		ID3D11Device* device{};
		ID3D11DeviceContext1 context;
		ID3DDeviceContextState state;
	}
	namespace features
	{
		struct Upscaling
		{
			VRLoadingStatusPolicy::Snapshot status{ VRLoadingStatusPolicy::Stage::Scene, 1000, 1 };
			auto GetVRLoadingStatus() const { return status; }
		} upscaling;
		struct RenderDoc
		{
			bool blocked = false;
			bool ShouldBlockUpscaling() const { return blocked; }
		} renderDoc;
	}
}
namespace VRDetection
{
	enum class RuntimeType
	{
		SteamVR,
		OpenComposite
	};
}
namespace Util
{
	bool SameIdentity(ID3D11Device* left, ID3D11Device* right) { return left && left == right; }
	unsigned contextIsolationDepth = 0;
	struct ScopedDeviceContextState
	{
		bool valid;
		ScopedDeviceContextState(ID3D11DeviceContext1* context, ID3DDeviceContextState* state) : valid(context && state)
		{
			if (valid)
				++contextIsolationDepth;
		}
		~ScopedDeviceContextState()
		{
			if (valid)
				--contextIsolationDepth;
		}
		explicit operator bool() const { return valid; }
	};
}
struct ID3D11Texture2D
{
	D3D11_TEXTURE2D_DESC desc;
	ID3D11Device* device = globals::d3d::device;
	void GetDesc(D3D11_TEXTURE2D_DESC* result) const { *result = desc; }
	void GetDevice(ID3D11Device** result) const { *result = device; }
};
struct VR
{
	struct
	{
		bool initialized = true;
		winrt::com_ptr<ID3D11DeviceContext1> immediateContext{ &globals::d3d::context };
		winrt::com_ptr<ID3DDeviceContextState> overlayContextState{ &globals::d3d::state };
	} inSceneResources;
	struct
	{
		bool isCompatible = true;
		VRDetection::RuntimeType runtimeType = VRDetection::RuntimeType::OpenComposite;
		bool hasOverlayInterface = false;
	} openVRInfo;
	struct Settings
	{
		enum class MenuOverlayPath
		{
			Auto,
			IVROverlay,
			InScene
		};
		MenuOverlayPath menuOverlayPath = MenuOverlayPath::InScene;
	} settings;
	std::atomic<std::uint64_t> loadingStatusTextureEpoch{ 1 };
	struct Draw
	{
		vr::EVREye eye;
		vr::VRTextureBounds_t bounds;
		bool compute;
	};
	std::vector<Draw> draws;
	bool computeAvailable = true;
	bool ShouldUseInSceneOverlay() const;
	void RenderInSceneOverlay(vr::EVREye eye, ID3D11Texture2D*, const vr::VRTextureBounds_t* bounds)
	{
		if (Util::contextIsolationDepth != 0)
			throw std::runtime_error("RTV fallback must own its own graphics-state scope");
		draws.push_back({ eye, *bounds, false });
	}
	void CompositeInSceneOverlaySubmitTexture(vr::EVREye eye, ID3D11Texture2D*, ID3D11UnorderedAccessView*,
		const D3D11_TEXTURE2D_DESC&, const vr::VRTextureBounds_t* bounds, bool* composited)
	{
		if (Util::contextIsolationDepth != 1)
			throw std::runtime_error("compute status must isolate the scene's graphics bindings");
		*composited = computeAvailable;
		if (*composited)
			draws.push_back({ eye, *bounds, true });
	}
	void RenderLoadingStatusKeepalive(vr::EVREye, ID3D11Texture2D*, ID3D11UnorderedAccessView*, const vr::VRTextureBounds_t&, std::uint64_t);
};
#define CS_GPU_PASS(label) static_cast<void>(label)
#include "loading_status_render.h"
#include "loading_status_route.h"

bool ShouldRenderShaderCompilationInHMD() { return true; }
#include "loading_status_filter.h"

using json = nlohmann::json;
json LoadingStatusJson(globals::features::Upscaling& a_upscaling)
{
	json result;
#include "loading_status_json.h"
	return result["loadingStatus"];
}
json LoadingStatusSchema()
{
	json descriptor;
#include "loading_status_schema.h"
	return descriptor["outputSchema"]["properties"]["status"]["properties"]["loadingStatus"];
}

void Require(bool condition, const char* message)
{
	if (!condition)
		throw std::runtime_error(message);
}

int main()
{
	try {
		ID3D11Device device, otherDevice;
		globals::d3d::device = &device;
		ID3D11Texture2D texture;
		ID3D11UnorderedAccessView clearedUAV;
		for (bool compute : { false, true }) {
			for (auto eye : { vr::Eye_Left, vr::Eye_Right }) {
				for (float left : { 0.0f, 0.5f }) {
					for (bool flipX : { false, true }) {
						for (bool flipY : { false, true }) {
							const vr::VRTextureBounds_t bounds{
								flipX ? left + 0.5f : left, flipY ? 1.0f : 0.0f,
								flipX ? left : left + 0.5f, flipY ? 0.0f : 1.0f
							};
							VR renderer;
							texture.desc.BindFlags = compute ? 0 : D3D11_BIND_RENDER_TARGET;
							renderer.RenderLoadingStatusKeepalive(eye, &texture, compute ? &clearedUAV : nullptr, bounds, 1);
							Require(renderer.draws.size() == 2, "a shared clear must repaint both stereo halves");
							Require(renderer.draws[0].eye == eye && renderer.draws[1].eye != eye, "both eye projections are required");
							Require(renderer.draws[0].compute == compute && renderer.draws[1].compute == compute,
								"UAV-only candidates must reuse the compute compositor without requiring an RTV");
							VRSubmitViewport::Viewport source, peer;
							const auto& peerBounds = renderer.draws[1].bounds;
							Require(VRSubmitViewport::Resolve(200, 100, bounds.uMin, bounds.vMin, bounds.uMax, bounds.vMax, source) &&
										VRSubmitViewport::Resolve(200, 100, peerBounds.uMin, peerBounds.vMin, peerBounds.uMax, peerBounds.vMax, peer),
								"both draw bounds must resolve");
							Require(source.x != peer.x && source.width == peer.width && source.flipX == peer.flipX && source.flipY == peer.flipY,
								"peer repaint must preserve orientation and use the opposite half");
						}
					}
				}
			}
		}
		VR renderer;
		const vr::VRTextureBounds_t full;
		texture.desc.BindFlags = D3D11_BIND_RENDER_TARGET;
		renderer.RenderLoadingStatusKeepalive(vr::Eye_Left, &texture, nullptr, full, 1);
		Require(renderer.draws.size() == 1, "a separate eye texture must be drawn once");
		for (unsigned rejection = 0; rejection < 10; ++rejection) {
			renderer.draws.clear();
			renderer.openVRInfo.isCompatible = rejection != 0;
			globals::features::upscaling.status.stage = rejection == 1 ? VRLoadingStatusPolicy::Stage::Hidden : VRLoadingStatusPolicy::Stage::Scene;
			texture.desc.ArraySize = rejection == 2 ? 2 : 1;
			texture.desc.BindFlags = rejection == 3 ? 0 : D3D11_BIND_RENDER_TARGET;
			texture.device = rejection == 4 ? &otherDevice : &device;
			renderer.inSceneResources.initialized = rejection != 5;
			renderer.loadingStatusTextureEpoch.store(rejection == 6 ? 2 : 1);
			const auto coverEpoch = rejection == 7 ? 2u : (rejection == 8 ? 0u : 1u);
			renderer.RenderLoadingStatusKeepalive(rejection == 9 ? static_cast<vr::EVREye>(2) : vr::Eye_Left,
				&texture, nullptr, full, coverEpoch);
			Require(renderer.draws.empty(), "unavailable status, route or resources must leave the cover alone");
		}
		renderer.computeAvailable = false;
		renderer.RenderLoadingStatusKeepalive(vr::Eye_Left, &texture, &clearedUAV, full, 1);
		Require(renderer.draws.size() == 1 && !renderer.draws[0].compute, "an unavailable compute path must fall back to a supported RTV");
		Require(Util::contextIsolationDepth == 0, "status rendering must restore graphics state");
		renderer.draws.clear();
		renderer.inSceneResources.overlayContextState.value = nullptr;
		texture.desc.BindFlags = 0;
		renderer.RenderLoadingStatusKeepalive(vr::Eye_Left, &texture, &clearedUAV, full, 1);
		Require(renderer.draws.empty(), "a missing context-state guard must preserve the cover");
		renderer.inSceneResources.overlayContextState.value = &globals::d3d::state;
		texture.desc.BindFlags = D3D11_BIND_RENDER_TARGET;
		for (const vr::VRTextureBounds_t invalid : {
				 vr::VRTextureBounds_t{ 0, 0, 0, 1 },
				 vr::VRTextureBounds_t{ std::numeric_limits<float>::quiet_NaN(), 0, 1, 1 } }) {
			renderer.draws.clear();
			renderer.RenderLoadingStatusKeepalive(vr::Eye_Left, &texture, nullptr, invalid, 1);
			Require(renderer.draws.empty(), "empty and non-finite bounds must never reach either renderer");
		}
		for (auto runtime : { VRDetection::RuntimeType::SteamVR, VRDetection::RuntimeType::OpenComposite }) {
			for (bool overlayInterface : { false, true }) {
				for (bool loading : { false, true }) {
					for (bool captureBlocked : { false, true }) {
						VR route;
						route.openVRInfo.runtimeType = runtime;
						route.openVRInfo.hasOverlayInterface = overlayInterface;
						globals::features::upscaling.status.stage = loading ? VRLoadingStatusPolicy::Stage::Scene : VRLoadingStatusPolicy::Stage::Hidden;
						globals::features::renderDoc.blocked = captureBlocked;
						const bool nativeOverride = runtime == VRDetection::RuntimeType::SteamVR && overlayInterface && (loading || captureBlocked);
						Require(route.ShouldUseInSceneOverlay() == !nativeOverride, "native status routing must respect runtime capability and restore the saved path");
					}
				}
			}
		}
		globals::features::renderDoc.blocked = false;

		ImDrawList status(nullptr), shader(nullptr), gameplay(nullptr);
		status._OwnerName = "VRLoadingStatus";
		shader._OwnerName = "ShaderCompilationInfo";
		gameplay._OwnerName = "PerformanceOverlay";
		status.IdxBuffer.resize(6);
		status.VtxBuffer.resize(4);
		ImDrawData source, filtered;
		source.CmdLists.push_back(&status);
		source.CmdLists.push_back(&shader);
		source.CmdLists.push_back(&gameplay);
		source.CmdListsCount = 3;
		globals::features::upscaling.status.stage = VRLoadingStatusPolicy::Stage::Scene;
		const auto* result = FilterStatusWindowsFromHMD(&source, filtered, true);
		Require(result->CmdListsCount == 1 && result->CmdLists[0] == &status && result->TotalIdxCount == 6 && result->TotalVtxCount == 4,
			"a protected headset must receive only the status window");
		globals::features::upscaling.status.stage = VRLoadingStatusPolicy::Stage::Hidden;
		Require(FilterStatusWindowsFromHMD(&source, filtered, false) == &source, "ordinary overlay routing must resume after release");
		const auto properties = LoadingStatusSchema().at("properties");
		for (auto stage : { VRLoadingStatusPolicy::Stage::Hidden, VRLoadingStatusPolicy::Stage::RenderScale, VRLoadingStatusPolicy::Stage::Scene }) {
			globals::features::upscaling.status = { stage, 1500, 7 };
			const auto statusJson = LoadingStatusJson(globals::features::upscaling);
			Require(statusJson.at("visible") == (stage != VRLoadingStatusPolicy::Stage::Hidden) &&
						statusJson.at("message") == (stage == VRLoadingStatusPolicy::Stage::Hidden ? "" : "Setting up render scale.") &&
						statusJson.at("elapsedMs") == 1500 && statusJson.at("displayDelayMs") == 1000 && statusJson.at("coverEpoch") == 7,
				"DevBench must describe the same status and timing as the UI");
			const auto& names = properties.at("stage").at("enum");
			Require(std::find(names.begin(), names.end(), statusJson.at("stage")) != names.end(), "schema must admit every status stage");
		}
		std::cout << "Stereo repaint, route/resource rejection, status-only filtering and DevBench JSON passed.\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
