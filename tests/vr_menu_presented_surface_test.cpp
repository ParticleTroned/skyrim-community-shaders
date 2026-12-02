#include "Features/VR/OpenVRDetection.h"
#include "Features/VR/WandSurfaceGeometry.h"
#include <d3d11.h>
#include <openvr.h>

#include <array>
#include <cmath>
#include <iostream>
#include <memory>
#include <mutex>
#include <stdexcept>

using Vector = WandSurfaceGeometry::Vector;

namespace
{
	std::mutex g_presentedMenuSurfaceMutex;
	unsigned nativeQueries = 0;
	bool nativeVisible = true;

	void Require(bool condition, const char* message)
	{
		if (!condition)
			throw std::runtime_error(message);
	}

	struct Texture
	{
		void GetDesc(D3D11_TEXTURE2D_DESC* desc) const { desc->Width = desc->Height = 1920; }
	};

	struct Overlay
	{
		bool IsOverlayVisible(vr::VROverlayHandle_t) const { return nativeVisible; }
		vr::EVROverlayError GetOverlayMouseScale(vr::VROverlayHandle_t, vr::HmdVector2_t* scale) const
		{
			*scale = { { 1920, 1920 } };
			return vr::VROverlayError_None;
		}
		vr::EVROverlayError GetTransformForOverlayCoordinates(vr::VROverlayHandle_t,
			vr::ETrackingUniverseOrigin, vr::HmdVector2_t coordinates, vr::HmdMatrix34_t* transform) const
		{
			++nativeQueries;
			transform->m[0][3] = coordinates.v[0] / 1920 - 0.5f;
			transform->m[1][3] = coordinates.v[1] / 1920 - 0.5f;
			transform->m[2][3] = -3;
			return vr::VROverlayError_None;
		}
	} nativeOverlay;

	struct Compositor
	{
		vr::ETrackingUniverseOrigin GetTrackingSpace() const { return vr::TrackingUniverseStanding; }
	} nativeCompositor;
}

namespace RE
{
	struct BSOpenVR
	{
		int vrContext = 0;
		static BSOpenVR* GetSingleton()
		{
			static BSOpenVR instance;
			return &instance;
		}
		static Overlay* GetIVROverlayFromContext(int*) { return &nativeOverlay; }
		static Compositor* GetIVRCompositor() { return &nativeCompositor; }
	};
}

namespace Util
{
	struct Matrix
	{
		Vector position;
		Vector Translation() const { return position; }
	};
	Matrix HmdMatrix34ToMatrix(const vr::HmdMatrix34_t& transform)
	{
		return { { transform.m[0][3], transform.m[1][3], transform.m[2][3] } };
	}
}

struct VR
{
	enum class OverlayType
	{
		HMD,
		Controller
	};
	struct PresentedMenuSurface
	{
		Vector topLeft{}, topRight{}, bottomLeft{};
		bool valid = false;
	};
	VRDetection::OpenVRDetectionResult openVRInfo;
	bool inScene = true, placementReady = true;
	vr::VROverlayHandle_t menuOverlayHandle = 1, menuControllerOverlayHandle = 2;
	std::unique_ptr<Texture> menuTexture = std::make_unique<Texture>();
	std::unique_ptr<Texture> menuControllerTexture = std::make_unique<Texture>();
	std::array<PresentedMenuSurface, 2> presentedMenuSurfaces{};
	bool ShouldUseInSceneOverlay() const { return inScene; }
	bool IsHMDMenuPlacementReady() const { return placementReady; }
	bool TryGetPresentedMenuSurface(OverlayType, PresentedMenuSurface&) const;
};

#include "vr_menu_presented_surface_under_test.h"

int main()
{
	try {
		for (const auto runtime : { VRDetection::RuntimeType::OpenComposite, VRDetection::RuntimeType::Unknown,
				 VRDetection::RuntimeType::SteamVR }) {
			VR menu;
			menu.openVRInfo.runtimeType = runtime;
			for (const auto type : { VR::OverlayType::HMD, VR::OverlayType::Controller }) {
				const auto slot = static_cast<std::size_t>(type);
				VR::PresentedMenuSurface surface;
				Require(!menu.TryGetPresentedMenuSurface(type, surface), "unpresented in-scene menu returned a surface");
				menu.presentedMenuSurfaces[slot] = { { -1, 1, -2 }, { 1, 1, -2 }, { -1, -1, -2 }, true };
				Require(menu.TryGetPresentedMenuSurface(type, surface) && surface.topLeft.z == -2,
					"in-scene menu lost its presented surface");

				menu.inScene = false;
				nativeQueries = 0;
				if (runtime == VRDetection::RuntimeType::SteamVR) {
					Require(menu.TryGetPresentedMenuSurface(type, surface) && surface.topLeft.z == -3 && nativeQueries == 3,
						"SteamVR did not query its current native surface");
					nativeVisible = false;
					Require(!menu.TryGetPresentedMenuSurface(type, surface), "hidden native overlay reused an old surface");
					nativeVisible = true;
				} else {
					Require(!menu.TryGetPresentedMenuSurface(type, surface),
						"native overlay reused stale in-scene hit geometry after a path switch");
					Require(nativeQueries == 0, "non-SteamVR runtime queried unsupported native coordinates");
				}
				menu.inScene = true;
				menu.placementReady = false;
				Require(menu.TryGetPresentedMenuSurface(type, surface) == (type == VR::OverlayType::Controller),
					"HMD placement readiness changed controller surface admission");
				menu.placementReady = true;
			}
		}
		std::cout << "Presented menu surface routing passed for both attachments and three runtimes\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
