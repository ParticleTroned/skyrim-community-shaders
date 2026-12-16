#define NOMINMAX
#include "Features/VR/OpenVRDetection.h"
#include "Features/VR/WandSurfaceGeometry.h"
#include <SimpleMath.h>
#include <openvr.h>

#include <array>
#include <cmath>
#include <iostream>
#include <stdexcept>

using DirectX::SimpleMath::Matrix;
using DirectX::SimpleMath::Vector3;

namespace
{
	void Require(bool condition, const char* message)
	{
		if (!condition)
			throw std::runtime_error(message);
	}
	struct SubmittedOverlay
	{
		Matrix pose = Matrix::Identity;
		float width = 0;
	};
	std::array<Matrix, 2> devicePoses;
	std::array<SubmittedOverlay, 3> submitted;
	bool deviceValid = true;
	bool contextValid = true;
	unsigned hidden = 0;
}

enum class ControllerDevice
{
	Primary,
	Secondary
};

namespace Util
{
#include "vr_menu_matrix_conversion_under_test.h"
#include "vr_menu_native_relative_under_test.h"

	struct Overlay
	{
		void SetOverlayTransformTrackedDeviceRelative(vr::VROverlayHandle_t handle, vr::TrackedDeviceIndex_t device, const vr::HmdMatrix34_t* transform)
		{
			submitted[handle].pose = HmdMatrix34ToMatrix(*transform) * devicePoses[device];
		}
		void SetOverlayTransformAbsolute(vr::VROverlayHandle_t handle, vr::ETrackingUniverseOrigin, const vr::HmdMatrix34_t* transform)
		{
			submitted[handle].pose = HmdMatrix34ToMatrix(*transform);
		}
		void SetOverlayWidthInMeters(vr::VROverlayHandle_t handle, float width) { submitted[handle].width = width; }
		void HideOverlay(vr::VROverlayHandle_t) { ++hidden; }
	} overlay;
	struct OpenVRContext
	{
		explicit OpenVRContext(bool) {}
		Overlay* overlay = &Util::overlay;
		bool HasOverlay() const { return contextValid; }
	};
	void SetOverlayInputFlags(Overlay*, vr::VROverlayHandle_t) {}
	vr::TrackedDeviceIndex_t GetControllerIndexForDevice(ControllerDevice, bool)
	{
		return deviceValid ? 1 : vr::k_unTrackedDeviceIndexInvalid;
	}
}

struct VR
{
	struct Config
	{
#include "vr_menu_scale_under_test.h"
	};
	struct Settings
	{
		enum class OverlayAttachMode
		{
			HMDOnly,
			ControllerOnly,
			Both
		};
	};
	enum class OverlayType
	{
		HMD,
		Controller
	};
	VRDetection::OpenVRDetectionResult openVRInfo;
	bool fixed = false, inScene = false, status = false, ready = true, lastKnownLeftHandedMode = false;
	float menuScaleValue = 1.6f;
	vr::VROverlayHandle_t menuOverlayHandle = 1, menuControllerOverlayHandle = 2;
	struct
	{
		Matrix m = Matrix::Identity;
	} fixedWorldOverlayPosition;
	Settings::OverlayAttachMode GetEffectiveMenuAttachMode() const { return Settings::OverlayAttachMode::Both; }
	ControllerDevice GetEffectiveMenuAttachController() const { return ControllerDevice::Secondary; }
	float GetEffectiveMenuScale() const { return menuScaleValue; }
	float GetEffectiveHMDMenuScale() const { return menuScaleValue * 1.1f; }
	Vector3 GetEffectiveHMDMenuOffset() const { return { .2f, -.1f, -3.0f }; }
	Vector3 GetEffectiveControllerMenuOffset() const { return { .1f, .3f, -.5f }; }
	bool UseFixedWorldMenuPositioning() const { return fixed && !status; }
	bool IsClosedMenuStatusOverlayActive() const { return status; }
	bool IsHMDMenuPlacementReady() const { return ready; }
	bool ShouldUseInSceneOverlay() const { return inScene; }
	void SetFixedOverlayToCurrentHMD() {}
	void UpdateFixedWorldPositioning() {}
	DirectX::XMFLOAT2 GetNativeMenuTransformScale(OverlayType type) const;
	void UpdateVROverlayPosition();
	void UpdateVROverlayControllerPosition();
};
using AttachMode = VR::Settings::OverlayAttachMode;
using WandPoses = decltype(devicePoses);

namespace
{
#include "vr_menu_native_scale_under_test.h"
	bool TryGetWandDeviceWorld(vr::TrackedDeviceIndex_t index, Matrix& result, const WandPoses* sampled)
	{
		if (!deviceValid || index >= devicePoses.size())
			return false;
		result = sampled ? (*sampled)[index] : devicePoses[index];
		return true;
	}
#include "vr_menu_native_hit_under_test.h"

	void CheckSnapshotIsolation()
	{
		VR menu;
		menu.inScene = true;
		const WandPoses captured{ Matrix::Identity, Matrix::Identity };
		devicePoses = { Matrix::CreateTranslation(10, 0, 0), Matrix::CreateTranslation(-10, 0, 0) };
		for (const auto type : { VR::OverlayType::HMD, VR::OverlayType::Controller }) {
			Matrix surface;
			Require(TryGetOverlayWorldMatrix(menu, type, surface, &captured), "captured placement was rejected");
			const auto offset = type == VR::OverlayType::HMD ? menu.GetEffectiveHMDMenuOffset() : menu.GetEffectiveControllerMenuOffset();
			Require((surface.Translation() - offset).Length() < 1e-5f,
				"menu geometry used a newer pose than the captured controller ray");
		}
	}
	void CheckSurface(const VR& vr, VR::OverlayType type)
	{
		Matrix surface;
		Require(TryGetOverlayWorldMatrix(vr, type, surface), "valid surface rejected");
		const auto& visible = submitted[type == VR::OverlayType::HMD ? 1 : 2];
		const float aspect = type == VR::OverlayType::HMD ? VR::Config::kHMDOverlayAspect : VR::Config::kOverlayAspect;
		const auto toVector = [](const Vector3& v) { return WandSurfaceGeometry::Vector{ v.x, v.y, v.z }; };
		const auto topLeft = Vector3::Transform(Vector3(-.5f, .5f, 0), surface);
		const WandSurfaceGeometry::Surface hitSurface{ toVector(topLeft),
			toVector(Vector3::Transform(Vector3(.5f, .5f, 0), surface) - topLeft),
			toVector(Vector3::Transform(Vector3(-.5f, -.5f, 0), surface) - topLeft) };
		if (vr.openVRInfo.runtimeType == VRDetection::RuntimeType::OpenComposite) {
			Require(std::abs(visible.pose.Right().LengthSquared() - 1) < 1e-5f &&
						std::abs(visible.pose.Up().LengthSquared() - 1) < 1e-5f &&
						std::abs(visible.pose.Backward().LengthSquared() - 1) < 1e-5f &&
						std::abs(visible.pose.Determinant() - 1) < 1e-5f,
				"OpenComposite received a non-rigid pose");
		}
		for (const float u : { .005f, .1f, .5f, .9f, .995f }) {
			for (const float v : { .005f, .1f, .5f, .9f, .995f }) {
				const auto pixel = Vector3::Transform(Vector3((u - .5f) * visible.width, (.5f - v) * visible.width * aspect, 0), visible.pose);
				const auto cursor = Vector3::Transform(Vector3(u - .5f, .5f - v, 0), surface);
				Require((cursor - pixel).Length() < 1e-5f, "cursor diverges from submitted menu away from centre");
				auto normal = visible.pose.Backward();
				normal.Normalize();
				WandSurfaceGeometry::Hit hit;
				Require(WandSurfaceGeometry::TryIntersect(hitSurface, toVector(pixel + normal), toVector(-normal), hit) &&
							std::abs(hit.u - u) < 1e-5f && std::abs(hit.v - v) < 1e-5f,
					"ray misses visible native pixel");
			}
		}
	}
}

#include "vr_menu_native_placement_under_test.h"

int main()
{
	try {
		CheckSnapshotIsolation();
		unsigned cases = 0;
		for (const auto runtime : { VRDetection::RuntimeType::OpenComposite, VRDetection::RuntimeType::SteamVR, VRDetection::RuntimeType::Unknown }) {
			for (const float scale : { 1.5f, 1.6f, 2.0f }) {
				for (const float yaw : { -2.5f, -.7f, 0.0f, .9f, 2.9f }) {
					devicePoses[0] = Matrix::CreateFromYawPitchRoll(yaw, .2f, -.1f) * Matrix::CreateTranslation(.4f, 1.6f, .3f);
					devicePoses[1] = Matrix::CreateFromYawPitchRoll(-yaw, -.3f, .4f) * Matrix::CreateTranslation(.2f, 1.2f, -.3f);
					for (const bool fixed : { false, true }) {
						VR menu;
						menu.openVRInfo.runtimeType = runtime;
						menu.menuScaleValue = scale;
						menu.fixed = fixed;
						menu.fixedWorldOverlayPosition.m = Matrix::CreateFromYawPitchRoll(yaw, 0, 0) * Matrix::CreateTranslation(.5f, 1.7f, -3);
						menu.UpdateVROverlayPosition();
						CheckSurface(menu, VR::OverlayType::HMD);
						CheckSurface(menu, VR::OverlayType::Controller);
						menu.UpdateVROverlayControllerPosition();
						CheckSurface(menu, VR::OverlayType::Controller);
						menu.inScene = true;
						for (const auto type : { VR::OverlayType::HMD, VR::OverlayType::Controller }) {
							Matrix surface;
							Require(TryGetOverlayWorldMatrix(menu, type, surface), "in-scene surface rejected");
							const auto hmdPose = fixed ? menu.fixedWorldOverlayPosition.m : Matrix::CreateTranslation(menu.GetEffectiveHMDMenuOffset()) * devicePoses[0];
							const auto expected = type == VR::OverlayType::HMD ?
							                          VR::Config::CreateHMDOverlayScaleMatrix(menu.GetEffectiveHMDMenuScale()) * hmdPose :
							                          VR::Config::CreateOverlayScaleMatrix(scale) * Matrix::CreateTranslation(menu.GetEffectiveControllerMenuOffset()) * devicePoses[1];
							for (const Vector3 point : { Vector3(-.5f, .5f, 0), Vector3(.5f, -.5f, 0) })
								Require((Vector3::Transform(point, surface) - Vector3::Transform(point, expected)).Length() < 1e-5f, "native correction changed in-scene geometry");
						}
						menu.inScene = false;
						menu.status = true;
						menu.UpdateVROverlayPosition();
						CheckSurface(menu, VR::OverlayType::HMD);
						++cases;
					}
				}
			}
		}
		VR menu;
		Matrix surface;
		menu.ready = false;
		Require(!TryGetOverlayWorldMatrix(menu, VR::OverlayType::HMD, surface), "unplaced HMD accepts hits");
		deviceValid = false;
		Require(!TryGetOverlayWorldMatrix(menu, VR::OverlayType::Controller, surface), "invalid controller accepts hits");
		menu.UpdateVROverlayControllerPosition();
		Require(hidden == 1, "invalid controller overlay was not hidden");
		std::cout << cases << " native placements, four surfaces and 25 cursor positions each; passed\n";
		return 0;
	} catch (const std::exception& e) {
		std::cerr << e.what() << '\n';
		return 1;
	}
}
