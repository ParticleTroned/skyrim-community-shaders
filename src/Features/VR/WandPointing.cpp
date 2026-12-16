#include "Features/VR.h"
#include "Features/VR/MenuTracking.h"
#include "Features/VR/OCUPointerClient.h"
#include "Features/VR/WandInteractionPolicy.h"
#include "Features/VR/WandPointerFilter.h"
#include "Features/VR/WandSurfaceGeometry.h"
#include "RE/B/BSOpenVR.h"
#include "Utils/VRUtils.h"

#include <SimpleMath.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <imgui_internal.h>
#include <openvr.h>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

using namespace DirectX::SimpleMath;
using AttachMode = VR::Settings::OverlayAttachMode;
using PolicyHand = WandInteractionPolicy::Hand;

namespace
{
	enum class WandPoseUpdateMode
	{
		None,
		KeepAlive,
		Active
	};

	struct WandPoseHistory
	{
		vr::TrackedDeviceIndex_t controllerIndex = vr::k_unTrackedDeviceIndexInvalid;
		Vector3 rayOrigin = Vector3::Zero;
		Vector3 rayDirection = Vector3::Zero;
		std::uint32_t activeFramesRemaining = 0;
		int activeFrame = -1;
		int keepAliveFrame = -1;
		int sampledFrame = -1;
		bool valid = false;
	};

	constexpr std::uint32_t kWandCursorActiveFrames = 24;
	constexpr float kWandIdlePositionMotionThresholdSq = 0.0075f * 0.0075f;
	constexpr float kWandIdleDirectionMotionThreshold = 0.00008f;
	constexpr float kWandHoverHapticDuration = 4.0f;

	OCUPointer::Client g_ocuPointerClient;
	OCUPointer::Client::Frame g_ocuPointerFrame;
	std::uint64_t g_ocuPointerSession = 0;
	bool g_ocuNeedsPresentedSurface = false;
	std::array<WandPoseHistory, 2> g_wandPoseHistory{};
	struct WandRayHistory
	{
		WandPointerFilter<3> direction;
		vr::TrackedDeviceIndex_t controllerIndex = vr::k_unTrackedDeviceIndexInvalid;
		vr::ETrackingUniverseOrigin trackingOrigin = vr::TrackingUniverseStanding;
		float pitchTrimDegrees = 0.0f;
		float beamDistance = 0.0f;
	};
	std::array<WandRayHistory, 2> g_wandRayHistory{};
	std::array<std::string, vr::k_unMaxTrackedDeviceCount> g_controllerRenderModelNames{};
	struct ControllerAimTransform
	{
		std::optional<Matrix> transform;
		std::string renderModelName;
		vr::ETrackedControllerRole role = vr::TrackedControllerRole_Invalid;
	};
	std::array<ControllerAimTransform, vr::k_unMaxTrackedDeviceCount> g_controllerAimTransforms{};

	bool IsIndividualController(ControllerDevice a_controller)
	{
		return a_controller == ControllerDevice::Primary || a_controller == ControllerDevice::Secondary;
	}

	std::size_t GetControllerSlot(ControllerDevice a_controller)
	{
		return a_controller == ControllerDevice::Secondary ? 1u : 0u;
	}

	std::uint32_t GetPhysicalHand(const VR& a_vr, ControllerDevice a_controller)
	{
		const bool left = (a_controller == ControllerDevice::Primary) == a_vr.lastKnownLeftHandedMode;
		return left ? 0u : 1u;
	}

	constexpr float kWandBeamColors[2][4]{
		{ 1.0f, 240.0f / 255.0f, 220.0f / 255.0f, 200.0f / 255.0f },
		{ 55.0f / 255.0f, 145.0f / 255.0f, 1.0f, 220.0f / 255.0f }
	};
	constexpr float kWandDotColors[2][4]{
		{ 1.0f, 250.0f / 255.0f, 240.0f / 255.0f, 0.95f },
		{ 225.0f / 255.0f, 245.0f / 255.0f, 1.0f, 0.95f }
	};

	ImVec4 ResolveWandPointerColor(const VR& a_vr, bool a_dot, ControllerDevice a_controller)
	{
		if (!IsIndividualController(a_controller))
			a_controller = a_vr.activeWandController;
		const float opacity = a_vr.settings.ShowBothWandLasers && a_controller != a_vr.activeWandController ?
		                          WandInteractionPolicy::InactivePointerOpacity :
		                          1.0f;
		bool pressed = a_controller == a_vr.activeWandController && ImGui::GetCurrentContext() && ImGui::GetIO().MouseDown[ImGuiMouseButton_Left];
		if (g_ocuPointerFrame.valid) {
			pressed = IsIndividualController(a_controller) &&
			          (g_ocuPointerFrame.snapshot.hands[GetPhysicalHand(a_vr, a_controller)].flags & ocu_pointer::TriggerDown);
			const auto& style = g_ocuPointerFrame.snapshot.style;
			const auto* color = a_dot ? style.dotColor[pressed ? 1 : 0] : style.beamColor[pressed ? 1 : 0];
			return ImVec4(color[0], color[1], color[2], color[3] * opacity);
		}
		const auto* color = a_dot ? kWandDotColors[pressed ? 1 : 0] : kWandBeamColors[pressed ? 1 : 0];
		return ImVec4(color[0], color[1], color[2], color[3] * opacity);
	}

	PolicyHand ToPolicyHand(ControllerDevice a_controller)
	{
		return a_controller == ControllerDevice::Primary   ? PolicyHand::Primary :
		       a_controller == ControllerDevice::Secondary ? PolicyHand::Secondary :
		                                                     PolicyHand::None;
	}

	ControllerDevice FromPolicyHand(PolicyHand a_hand)
	{
		return a_hand == PolicyHand::Primary   ? ControllerDevice::Primary :
		       a_hand == PolicyHand::Secondary ? ControllerDevice::Secondary :
		                                         ControllerDevice::Both;
	}

	WandPoseUpdateMode GetWandPoseUpdateMode(
		ControllerDevice a_controller,
		bool a_forceCursorUpdate,
		vr::TrackedDeviceIndex_t a_controllerIndex,
		const Vector3& a_rayOrigin,
		const Vector3& a_rayDirection)
	{
		auto& history = g_wandPoseHistory[GetControllerSlot(a_controller)];
		const int frame = ImGui::GetFrameCount();
		const bool firstSample = history.sampledFrame != frame;
		history.sampledFrame = frame;
		bool moved = true;
		if (!a_forceCursorUpdate && history.valid && history.controllerIndex == a_controllerIndex) {
			const float positionDeltaSq = (a_rayOrigin - history.rayOrigin).LengthSquared();
			const float directionDot = std::clamp(a_rayDirection.Dot(history.rayDirection), -1.0f, 1.0f);
			const float directionDelta = 1.0f - directionDot;
			moved = positionDeltaSq > kWandIdlePositionMotionThresholdSq ||
			        directionDelta > kWandIdleDirectionMotionThreshold;
		}

		history.controllerIndex = a_controllerIndex;
		// Accumulate deliberate slow movement instead of losing it below a per-sample threshold.
		if (moved) {
			history.rayOrigin = a_rayOrigin;
			history.rayDirection = a_rayDirection;
		}
		history.valid = true;

		if (a_forceCursorUpdate || moved) {
			history.activeFramesRemaining = kWandCursorActiveFrames;
			history.activeFrame = frame;
		}
		// Trigger and ownership consumers must see the same movement for this frame.
		if (history.activeFrame == frame)
			return WandPoseUpdateMode::Active;
		if (history.activeFramesRemaining > 0 || history.keepAliveFrame == frame) {
			if (firstSample) {
				history.keepAliveFrame = frame;
				--history.activeFramesRemaining;
			}
			return WandPoseUpdateMode::KeepAlive;
		}
		return WandPoseUpdateMode::None;
	}

	void ResetWandPoseTracking()
	{
		g_wandPoseHistory = {};
		g_wandRayHistory = {};
	}

	bool TryGetControllerRenderModelName(vr::TrackedDeviceIndex_t a_controllerIndex, std::string& a_name)
	{
		if (a_controllerIndex >= g_controllerRenderModelNames.size())
			return false;
		auto& cachedName = g_controllerRenderModelNames[a_controllerIndex];
		if (!cachedName.empty()) {
			a_name = cachedName;
			return true;
		}

		auto* system = RE::BSOpenVR::GetIVRSystem();
		if (!system)
			return false;
		vr::ETrackedPropertyError error = vr::TrackedProp_Success;
		const std::uint32_t requiredLength = system->GetStringTrackedDeviceProperty(
			a_controllerIndex, vr::Prop_RenderModelName_String, nullptr, 0, &error);
		if (requiredLength <= 1 || requiredLength > vr::k_unMaxPropertyStringSize ||
			(error != vr::TrackedProp_BufferTooSmall && error != vr::TrackedProp_Success))
			return false;

		std::vector<char> buffer(requiredLength);
		error = vr::TrackedProp_Success;
		if (system->GetStringTrackedDeviceProperty(
				a_controllerIndex,
				vr::Prop_RenderModelName_String,
				buffer.data(),
				static_cast<std::uint32_t>(buffer.size()),
				&error) == 0 ||
			error != vr::TrackedProp_Success) {
			return false;
		}
		cachedName.assign(buffer.data());
		a_name = cachedName;
		return !a_name.empty();
	}

	bool TryGetControllerAimTransform(vr::TrackedDeviceIndex_t a_controllerIndex, Matrix& a_controllerToAim)
	{
		if (a_controllerIndex >= g_controllerAimTransforms.size())
			return false;
		auto& cached = g_controllerAimTransforms[a_controllerIndex];
		const auto useCached = [&] {
			if (!cached.transform)
				return false;
			a_controllerToAim = *cached.transform;
			return true;
		};
		auto* renderModels = RE::BSOpenVR::GetIVRRenderModels();
		auto* system = RE::BSOpenVR::GetIVRSystem();
		if (!renderModels || !system)
			return useCached();

		const auto role = system->GetControllerRoleForTrackedDeviceIndex(a_controllerIndex);
		if (role != vr::TrackedControllerRole_LeftHand && role != vr::TrackedControllerRole_RightHand)
			return useCached();
		if (cached.transform && cached.role != role) {
			cached = {};
			g_controllerRenderModelNames[a_controllerIndex].clear();
		}
		vr::VRControllerState_t controllerState{};
		if (!Util::TryGetRuntimeControllerState(a_controllerIndex, controllerState))
			return useCached();

		const auto tryModel = [&](std::string_view model) {
			if (model.empty())
				return false;
			vr::RenderModel_ControllerMode_State_t modeState{};
			vr::RenderModel_ComponentState_t componentState{};
			if (!renderModels->GetComponentState(model.data(), "tip", &controllerState, &modeState, &componentState))
				return false;
			const Matrix candidate = Util::HmdMatrix34ToMatrix(componentState.mTrackingToComponentLocal);
			if (DirectX::XMMatrixIsNaN(candidate) || DirectX::XMMatrixIsInfinite(candidate) ||
				candidate.Forward().LengthSquared() <= 0.25f)
				return false;
			cached.transform = candidate;
			cached.renderModelName = model;
			cached.role = role;
			a_controllerToAim = candidate;
			return true;
		};
		// A temporary failure must not change the device's accepted aim convention.
		if (cached.transform)
			return tryModel(cached.renderModelName) || useCached();

		const std::string_view canonicalHandName = role == vr::TrackedControllerRole_LeftHand ? "renderLeftHand" : "renderRightHand";
		std::string hardwareRenderModelName;
		TryGetControllerRenderModelName(a_controllerIndex, hardwareRenderModelName);
		const bool preferCanonicalHandName = globals::features::vr.openVRInfo.runtimeType == VRDetection::RuntimeType::OpenComposite;
		const std::array<std::string_view, 2> candidates = preferCanonicalHandName ?
		                                                       std::array<std::string_view, 2>{ canonicalHandName, hardwareRenderModelName } :
		                                                       std::array<std::string_view, 2>{ hardwareRenderModelName, canonicalHandName };
		for (const auto model : candidates) {
			if (tryModel(model))
				return true;
		}
		return false;
	}

	using WandPoses = std::array<vr::TrackedDevicePose_t, vr::k_unMaxTrackedDeviceCount>;

	bool TryGetWandPoses(VRMenuTracking::Frame& frame)
	{
		if (!VRMenuTracking::poses.Read(frame))
			return false;
		for (std::size_t device = 0; device < frame.poses.size(); ++device) {
			if (!frame.poses[device].bDeviceIsConnected) {
				g_controllerAimTransforms[device] = {};
				g_controllerRenderModelNames[device].clear();
			}
		}
		return true;
	}

	bool TryGetWandDeviceWorld(vr::TrackedDeviceIndex_t a_index, Matrix& a_world, const WandPoses* a_sampledPoses = nullptr)
	{
		VRMenuTracking::Frame localFrame;
		if (!a_sampledPoses) {
			// Input must never advance or block the compositor's frame lifecycle.
			if (!TryGetWandPoses(localFrame))
				return false;
			a_sampledPoses = &localFrame.poses;
		}
		if (a_index >= a_sampledPoses->size())
			return false;
		const auto& pose = (*a_sampledPoses)[a_index];
		if (!pose.bPoseIsValid || !pose.bDeviceIsConnected)
			return false;
		a_world = Util::HmdMatrix34ToMatrix(pose.mDeviceToAbsoluteTracking);
		return true;
	}

	bool TryGetControllerPointingRay(
		vr::TrackedDeviceIndex_t a_controllerIndex,
		float a_pitchAdjustmentDegrees,
		Vector3& a_rayOrigin,
		Vector3& a_rayDirection,
		bool& a_usedAimComponent,
		const WandPoses* a_sampledPoses = nullptr)
	{
		if (g_ocuPointerFrame.providerAvailable) {
			a_usedAimComponent = false;
			auto* system = RE::BSOpenVR::GetIVRSystem();
			if (!g_ocuPointerFrame.valid || !system)
				return false;
			const auto role = system->GetControllerRoleForTrackedDeviceIndex(a_controllerIndex);
			if (role != vr::TrackedControllerRole_LeftHand && role != vr::TrackedControllerRole_RightHand)
				return false;
			const auto& hand = g_ocuPointerFrame.snapshot.hands[role == vr::TrackedControllerRole_LeftHand ? 0 : 1];
			if ((hand.flags & (ocu_pointer::RayValid | ocu_pointer::InputAvailable)) !=
				(ocu_pointer::RayValid | ocu_pointer::InputAvailable))
				return false;
			a_rayOrigin = Vector3(hand.origin[0], hand.origin[1], hand.origin[2]);
			a_rayDirection = Vector3(hand.direction[0], hand.direction[1], hand.direction[2]);
			return true;
		}

		Matrix controllerWorld;
		if (!TryGetWandDeviceWorld(a_controllerIndex, controllerWorld, a_sampledPoses))
			return false;
		Matrix pointingWorld = controllerWorld;
		Matrix controllerToAim;
		// A render-model tip may be a fixed profile transform. It does not include
		// OpenComposite's independent menu-laser calibration or smoothing.
		a_usedAimComponent = TryGetControllerAimTransform(a_controllerIndex, controllerToAim);
		if (a_usedAimComponent)
			pointingWorld = controllerToAim * controllerWorld;
		if (std::abs(a_pitchAdjustmentDegrees) > 1e-4f) {
			const Matrix pitchAdjustment = Matrix::CreateRotationX(
				DirectX::XMConvertToRadians(a_pitchAdjustmentDegrees));
			pointingWorld = pitchAdjustment * pointingWorld;
		}

		a_rayOrigin = pointingWorld.Translation();
		a_rayDirection = pointingWorld.Forward();
		if (!std::isfinite(a_rayOrigin.x) ||
			!std::isfinite(a_rayOrigin.y) ||
			!std::isfinite(a_rayOrigin.z) ||
			!std::isfinite(a_rayDirection.x) ||
			!std::isfinite(a_rayDirection.y) ||
			!std::isfinite(a_rayDirection.z) ||
			a_rayDirection.LengthSquared() < 1e-6f) {
			return false;
		}
		a_rayDirection.Normalize();
		return true;
	}

	bool TryGetOverlayWorldMatrix(const VR& a_vr, VR::OverlayType a_type, Matrix& a_overlayWorld, const WandPoses* a_sampledPoses = nullptr)
	{
		if (a_type == VR::OverlayType::HMD && !a_vr.IsHMDMenuPlacementReady())
			return false;

		if (a_type == VR::OverlayType::HMD) {
			if (a_vr.UseFixedWorldMenuPositioning()) {
				a_overlayWorld = a_vr.fixedWorldOverlayPosition.m;
			} else {
				Matrix hmdWorld;
				if (!TryGetWandDeviceWorld(vr::k_unTrackedDeviceIndex_Hmd, hmdWorld, a_sampledPoses))
					return false;
				const Matrix offset = Matrix::CreateTranslation(a_vr.GetEffectiveHMDMenuOffset());
				a_overlayWorld = offset * hmdWorld;
			}
		} else {
			const vr::TrackedDeviceIndex_t attachIndex = Util::GetControllerIndexForDevice(
				a_vr.GetEffectiveMenuAttachController(), a_vr.lastKnownLeftHandedMode);
			if (attachIndex == vr::k_unTrackedDeviceIndexInvalid)
				return false;
			Matrix attachWorld;
			if (!TryGetWandDeviceWorld(attachIndex, attachWorld, a_sampledPoses))
				return false;
			const Matrix offset = Matrix::CreateTranslation(a_vr.GetEffectiveControllerMenuOffset());
			a_overlayWorld = offset * attachWorld;
		}

		const float menuScale = a_vr.GetEffectiveMenuScale();
		if (!std::isfinite(menuScale) || menuScale < 1e-4f)
			return false;
		Matrix overlayScale;
		if (a_vr.ShouldUseInSceneOverlay()) {
			overlayScale = a_type == VR::OverlayType::HMD ?
			                   VR::Config::CreateHMDOverlayScaleMatrix(a_vr.GetEffectiveHMDMenuScale()) :
			                   VR::Config::CreateOverlayScaleMatrix(menuScale);
		} else {
			const float width = a_type == VR::OverlayType::HMD ? a_vr.GetEffectiveHMDMenuScale() : menuScale;
			const float aspect = a_type == VR::OverlayType::HMD ? VR::Config::kHMDOverlayAspect : VR::Config::kOverlayAspect;
			const auto transformScale = a_vr.GetNativeMenuTransformScale(a_type);
			const auto extent = WandSurfaceGeometry::GetNativeOverlayExtent(width, transformScale.x, transformScale.y, aspect);
			overlayScale = Matrix::CreateScale(extent.width, extent.height, 1.0f);
		}
		a_overlayWorld = overlayScale * a_overlayWorld;
		return true;
	}

	bool TryComputeOverlayIntersection(
		const VR& a_vr,
		VR::OverlayType a_type,
		const Vector3& a_rayOrigin,
		const Vector3& a_rayDirection,
		ImVec2& a_outUV,
		float& a_outDistance,
		bool& a_outUsedPresentedSurface,
		const WandPoses* a_sampledPoses = nullptr)
	{
		VR::PresentedMenuSurface presentedSurface;
		a_outUsedPresentedSurface = a_vr.TryGetPresentedMenuSurface(a_type, presentedSurface);
		if (!a_outUsedPresentedSurface) {
			if (!WandInteractionPolicy::CanReconstructSurface(a_vr.ShouldUseInSceneOverlay(),
					a_vr.openVRInfo.runtimeType == VRDetection::RuntimeType::SteamVR,
					g_ocuPointerFrame.providerAvailable, g_ocuNeedsPresentedSurface))
				return false;
			// Startup and legacy IVROverlay fallback. The in-scene renderer replaces
			// this with the exact world-space vertices after its first presentation.
			Matrix overlayWorld;
			if (!TryGetOverlayWorldMatrix(a_vr, a_type, overlayWorld, a_sampledPoses))
				return false;
			presentedSurface.topLeft = Vector3::Transform(Vector3(-0.5f, 0.5f, 0.0f), overlayWorld);
			presentedSurface.topRight = Vector3::Transform(Vector3(0.5f, 0.5f, 0.0f), overlayWorld);
			presentedSurface.bottomLeft = Vector3::Transform(Vector3(-0.5f, -0.5f, 0.0f), overlayWorld);
		}

		// These vertices are the same geometry the player sees. The Gram solve
		// recovers independent coordinates along both transformed quad axes.
		const auto toGeometryVector = [](const Vector3& a_value) {
			return WandSurfaceGeometry::Vector{ a_value.x, a_value.y, a_value.z };
		};
		const WandSurfaceGeometry::Surface surface{
			toGeometryVector(presentedSurface.topLeft),
			toGeometryVector(presentedSurface.topRight - presentedSurface.topLeft),
			toGeometryVector(presentedSurface.bottomLeft - presentedSurface.topLeft)
		};
		WandSurfaceGeometry::Hit hit{};
		if (!WandSurfaceGeometry::TryIntersect(
				surface,
				toGeometryVector(a_rayOrigin),
				toGeometryVector(a_rayDirection),
				hit)) {
			return false;
		}

		a_outUV = ImVec2(hit.u, hit.v);
		a_outDistance = hit.distance;
		return true;
	}

	bool TryComputeNearestIntersection(
		const VR& a_vr,
		const Vector3& a_rayOrigin,
		const Vector3& a_rayDirection,
		ImVec2& a_outUV,
		float& a_outDistance,
		VR::OverlayType& a_outType,
		bool& a_outUsedPresentedSurface,
		const WandPoses* a_sampledPoses = nullptr)
	{
		bool intersected = false;
		a_outDistance = (std::numeric_limits<float>::max)();
		auto considerOverlay = [&](VR::OverlayType a_type) {
			ImVec2 uv;
			float distance = 0.0f;
			bool usedPresentedSurface = false;
			if (TryComputeOverlayIntersection(a_vr, a_type, a_rayOrigin, a_rayDirection, uv, distance, usedPresentedSurface, a_sampledPoses) && distance < a_outDistance) {
				intersected = true;
				a_outUV = uv;
				a_outDistance = distance;
				a_outType = a_type;
				a_outUsedPresentedSurface = usedPresentedSurface;
			}
		};

		const auto attachMode = a_vr.GetEffectiveMenuAttachMode();
		if (attachMode == AttachMode::HMDOnly || attachMode == AttachMode::Both)
			considerOverlay(VR::OverlayType::HMD);
		if (attachMode == AttachMode::ControllerOnly || attachMode == AttachMode::Both)
			considerOverlay(VR::OverlayType::Controller);
		return intersected;
	}

	void UpdateWandScreenPosition(VR& a_vr, ControllerDevice a_controller)
	{
		auto& hand = a_vr.wandHandStates[GetControllerSlot(a_controller)];
		const auto displaySize = ImGui::GetIO().DisplaySize;
		if (!hand.isIntersecting || !std::isfinite(hand.uvCoordinates.x) || !std::isfinite(hand.uvCoordinates.y) ||
			!std::isfinite(displaySize.x) || !std::isfinite(displaySize.y) ||
			displaySize.x <= 0.0f || displaySize.y <= 0.0f)
			return;
		hand.screenPosition = ImVec2(hand.uvCoordinates.x * displaySize.x, hand.uvCoordinates.y * displaySize.y);
		hand.hasScreenPosition = true;
	}

	void SmoothWandRay(VR& a_vr, ControllerDevice a_controller, const VRMenuTracking::Frame& a_frame)
	{
		auto& hand = a_vr.wandHandStates[GetControllerSlot(a_controller)];
		auto& history = g_wandRayHistory[GetControllerSlot(a_controller)];
		if (history.controllerIndex != hand.controllerIndex ||
			history.trackingOrigin != a_frame.origin ||
			history.pitchTrimDegrees != a_vr.settings.WandAimPitchTrimDegrees) {
			history = {};
			history.controllerIndex = hand.controllerIndex;
			history.trackingOrigin = a_frame.origin;
			history.pitchTrimDegrees = a_vr.settings.WandAimPitchTrimDegrees;
		}
		const auto filtered = history.direction.Update(
			{ hand.rayDirection.x, hand.rayDirection.y, hand.rayDirection.z }, a_frame.seconds);
		const Vector3 direction(filtered[0], filtered[1], filtered[2]);
		if (direction.LengthSquared() > 1e-6f) {
			hand.rayDirection = direction;
			hand.rayDirection.Normalize();
		}
	}

	void SampleWandHand(VR& a_vr, ControllerDevice a_controller, bool a_forceCursorUpdate, const VRMenuTracking::Frame& a_frame)
	{
		auto& hand = a_vr.wandHandStates[GetControllerSlot(a_controller)];
		auto& history = g_wandRayHistory[GetControllerSlot(a_controller)];
		hand = {};
		hand.usingOCUPointer = a_vr.ocuPointerAvailable;
		hand.controllerIndex = Util::GetControllerIndexForDevice(a_controller, a_vr.lastKnownLeftHandedMode);
		if (hand.controllerIndex == vr::k_unTrackedDeviceIndexInvalid || !TryGetControllerPointingRay(
																			 hand.controllerIndex,
																			 a_vr.settings.WandAimPitchTrimDegrees,
																			 hand.rayOrigin,
																			 hand.rayDirection,
																			 hand.usingAimComponent, &a_frame.poses)) {
			history = {};
			return;
		}

		hand.poseValid = true;
		const WandPoseUpdateMode updateMode = GetWandPoseUpdateMode(
			a_controller,
			a_forceCursorUpdate,
			hand.controllerIndex,
			hand.rayOrigin,
			hand.rayDirection);
		hand.moved = updateMode == WandPoseUpdateMode::Active;
		if (!hand.usingOCUPointer)
			SmoothWandRay(a_vr, a_controller, a_frame);
		else
			history = {};
		hand.isIntersecting = TryComputeNearestIntersection(
			a_vr,
			hand.rayOrigin,
			hand.rayDirection,
			hand.uvCoordinates,
			hand.hitDistance,
			hand.overlayType,
			hand.usingPresentedSurface, hand.usingOCUPointer ? nullptr : &a_frame.poses);
		if (hand.isIntersecting)
			history.beamDistance = hand.hitDistance;
		else if (history.beamDistance <= 0.0f)
			history.beamDistance = -a_vr.GetEffectiveHMDMenuOffset().z;
		hand.beamEndpoint = hand.rayOrigin + hand.rayDirection * history.beamDistance;
	}
}

bool VR::ComputeWandIntersectionForOverlayType(OverlayType a_type, vr::TrackedDeviceIndex_t a_controllerIndex, ImVec2& a_outUV)
{
	VRMenuTracking::Frame frame;
	if (!g_ocuPointerFrame.providerAvailable && !TryGetWandPoses(frame))
		return false;
	const auto* sampledPoses = g_ocuPointerFrame.providerAvailable ? nullptr : &frame.poses;
	Vector3 rayOrigin = Vector3::Zero;
	Vector3 rayDirection = Vector3::Zero;
	bool usedAimComponent = false;
	if (!TryGetControllerPointingRay(a_controllerIndex, settings.WandAimPitchTrimDegrees, rayOrigin, rayDirection, usedAimComponent, sampledPoses))
		return false;
	float distance = 0.0f;
	bool usedPresentedSurface = false;
	const bool intersected = TryComputeOverlayIntersection(*this, a_type, rayOrigin, rayDirection, a_outUV, distance, usedPresentedSurface, sampledPoses);
	wandState.rayOrigin = rayOrigin;
	wandState.rayDirection = rayDirection;
	wandState.usingAimComponent = usedAimComponent;
	wandState.usingOCUPointer = ocuPointerAvailable;
	wandState.ocuFrameId = ocuPointerFrameId;
	wandState.usingPresentedSurface = usedPresentedSurface;
	return intersected;
}

bool VR::ComputeWandIntersection(vr::TrackedDeviceIndex_t a_controllerIndex, ImVec2& a_outUV)
{
	VRMenuTracking::Frame frame;
	if (!g_ocuPointerFrame.providerAvailable && !TryGetWandPoses(frame)) {
		wandState.isIntersecting = false;
		return false;
	}
	const auto* sampledPoses = g_ocuPointerFrame.providerAvailable ? nullptr : &frame.poses;
	Vector3 rayOrigin = Vector3::Zero;
	Vector3 rayDirection = Vector3::Zero;
	bool usedAimComponent = false;
	if (!TryGetControllerPointingRay(a_controllerIndex, settings.WandAimPitchTrimDegrees, rayOrigin, rayDirection, usedAimComponent, sampledPoses)) {
		wandState.isIntersecting = false;
		return false;
	}
	float distance = 0.0f;
	OverlayType overlayType = OverlayType::HMD;
	bool usedPresentedSurface = false;
	const bool intersected = TryComputeNearestIntersection(*this, rayOrigin, rayDirection, a_outUV, distance, overlayType, usedPresentedSurface, sampledPoses);
	wandState.rayOrigin = rayOrigin;
	wandState.rayDirection = rayDirection;
	wandState.usingAimComponent = usedAimComponent;
	wandState.usingOCUPointer = ocuPointerAvailable;
	wandState.ocuFrameId = ocuPointerFrameId;
	wandState.usingPresentedSurface = usedPresentedSurface;
	wandState.isIntersecting = intersected;
	if (intersected) {
		wandState.uvCoordinates = a_outUV;
		wandState.overlayType = overlayType;
		wandState.controllerIndex = a_controllerIndex;
	}
	return intersected;
}

ControllerDevice VR::GetWandPointingControllerDevice() const
{
	if (IsIndividualController(activeWandController))
		return activeWandController;
	const auto attachMode = GetEffectiveMenuAttachMode();
	if (attachMode == AttachMode::ControllerOnly || attachMode == AttachMode::Both) {
		return GetEffectiveMenuAttachController() == ControllerDevice::Primary ?
		           ControllerDevice::Secondary :
		           ControllerDevice::Primary;
	}
	return ControllerDevice::Primary;
}

vr::TrackedDeviceIndex_t VR::GetWandPointingControllerIndex() const
{
	return Util::GetControllerIndexForDevice(GetWandPointingControllerDevice(), lastKnownLeftHandedMode);
}

void VR::UpdateCursorFromWandPointing(bool a_forceCursorUpdate, ControllerDevice a_preferredController)
{
	RefreshOCUPointerState();
	if (!CanUseWandPointing() || !globals::menu || !globals::menu->IsMenuSessionOpen())
		return;
	ImGuiIO& io = ImGui::GetIO();
	io.WantSetMousePos = false;

	VRMenuTracking::Frame frame;
	if (!ocuPointerAvailable && !TryGetWandPoses(frame)) {
		wandState = {};
		wandHandStates = {};
		ResetWandPoseTracking();
		return;
	}
	for (const ControllerDevice controller : { ControllerDevice::Primary, ControllerDevice::Secondary }) {
		const bool pressed = a_forceCursorUpdate && a_preferredController == controller;
		SampleWandHand(*this, controller, pressed, frame);
		if (!wandHandStates[GetControllerSlot(controller)].poseValid)
			g_wandPoseHistory[GetControllerSlot(controller)] = {};
		UpdateWandScreenPosition(*this, controller);
	}
	// Arbitration can deny a geometrically valid hit; select only after it resolves.
	UpdateOCUPointerOwnership();
	const auto candidate = [&](ControllerDevice controller) {
		const auto& hand = wandHandStates[GetControllerSlot(controller)];
		const bool eligible = hand.poseValid && (!ocuPointerAvailable || hand.ocuOwnsInput);
		return WandInteractionPolicy::Candidate{ eligible && hand.isIntersecting, hand.moved, hand.hitDistance, eligible };
	};
	const auto previousController = activeWandController;
	activeWandController = FromPolicyHand(WandInteractionPolicy::SelectActiveHand(
		ToPolicyHand(capturedWandController),
		ToPolicyHand(a_preferredController),
		ToPolicyHand(activeWandController),
		candidate(ControllerDevice::Primary),
		candidate(ControllerDevice::Secondary)));

	if (ocuPointerAvailable && activeWandController != previousController)
		UpdateOCUPointerOwnership();
	if (!IsIndividualController(activeWandController)) {
		wandState = {};
		return;
	}
	auto& activeHand = wandHandStates[GetControllerSlot(activeWandController)];
	wandState.isIntersecting = activeHand.isIntersecting;
	wandState.isActivelyDrivingCursor = activeHand.isIntersecting && activeHand.moved;
	wandState.uvCoordinates = activeHand.uvCoordinates;
	wandState.overlayType = activeHand.overlayType;
	wandState.controllerIndex = activeHand.controllerIndex;
	wandState.rayOrigin = activeHand.rayOrigin;
	wandState.rayDirection = activeHand.rayDirection;
	wandState.usingAimComponent = activeHand.usingAimComponent;
	wandState.usingOCUPointer = activeHand.usingOCUPointer;
	wandState.ocuFrameId = ocuPointerFrameId;
	wandState.usingPresentedSurface = activeHand.usingPresentedSurface;
	if (!activeHand.isIntersecting)
		return;

	if (!activeHand.hasScreenPosition)
		return;
	const ImVec2 screenPosition = activeHand.screenPosition;
	io.MousePos = screenPosition;
	io.AddMousePosEvent(screenPosition.x, screenPosition.y);
	io.WantSetMousePos = true;
}

bool VR::UpdateWandPoseOwnershipSignal()
{
	bool anyMeaningfulMovement = false;
	for (const ControllerDevice controller : { ControllerDevice::Primary, ControllerDevice::Secondary }) {
		const vr::TrackedDeviceIndex_t controllerIndex = Util::GetControllerIndexForDevice(controller, lastKnownLeftHandedMode);
		if (controllerIndex == vr::k_unTrackedDeviceIndexInvalid)
			continue;
		Vector3 rayOrigin = Vector3::Zero;
		Vector3 rayDirection = Vector3::Zero;
		bool usedAimComponent = false;
		if (!TryGetControllerPointingRay(controllerIndex, settings.WandAimPitchTrimDegrees, rayOrigin, rayDirection, usedAimComponent))
			continue;
		auto& history = g_wandPoseHistory[GetControllerSlot(controller)];
		const bool hadPreviousPose = history.valid && history.controllerIndex == controllerIndex;
		const WandPoseUpdateMode updateMode = GetWandPoseUpdateMode(
			controller, false, controllerIndex, rayOrigin, rayDirection);
		anyMeaningfulMovement = anyMeaningfulMovement || (hadPreviousPose && updateMode == WandPoseUpdateMode::Active);
	}
	wandState.isIntersecting = false;
	wandState.isActivelyDrivingCursor = false;
	return anyMeaningfulMovement;
}

bool VR::IsWandControllerIntersecting(ControllerDevice a_controller) const
{
	return IsIndividualController(a_controller) && wandHandStates[GetControllerSlot(a_controller)].isIntersecting;
}

bool VR::TryCaptureWandController(ControllerDevice a_controller)
{
	if (!IsIndividualController(a_controller) || !IsWandControllerIntersecting(a_controller))
		return false;
	if (ocuPointerAvailable && !wandHandStates[GetControllerSlot(a_controller)].ocuOwnsInput)
		return false;
	if (IsIndividualController(capturedWandController) && capturedWandController != a_controller)
		return false;
	capturedWandController = a_controller;
	activeWandController = a_controller;
	return true;
}

void VR::ReleaseWandControllerCapture(ControllerDevice a_controller)
{
	if (capturedWandController == a_controller)
		capturedWandController = ControllerDevice::Both;
}

void VR::TriggerWandHaptic(ControllerDevice a_controller, float a_duration)
{
	if (!IsIndividualController(a_controller))
		return;
	auto* openVR = RE::BSOpenVR::GetSingleton();
	auto* system = openVR ? openVR->vrSystem : nullptr;
	const vr::TrackedDeviceIndex_t controllerIndex = Util::GetControllerIndexForDevice(a_controller, lastKnownLeftHandedMode);
	if (!openVR || !system || controllerIndex == vr::k_unTrackedDeviceIndexInvalid)
		return;
	const auto role = system->GetControllerRoleForTrackedDeviceIndex(controllerIndex);
	if (role != vr::TrackedControllerRole_LeftHand && role != vr::TrackedControllerRole_RightHand)
		return;
	openVR->TriggerHapticPulse(role == vr::TrackedControllerRole_RightHand, std::clamp(a_duration, 0.0f, 25.0f));
}

void VR::UpdateWandHoverFeedback()
{
	if (!CanUseWandPointing() || !wandState.isIntersecting || !IsIndividualController(activeWandController)) {
		lastWandHoveredID = 0;
		lastWandHoveredController = ControllerDevice::Both;
		return;
	}
	const ImGuiID hoveredID = ImGui::GetHoveredID();
	if (hoveredID != 0 && (hoveredID != lastWandHoveredID || activeWandController != lastWandHoveredController))
		TriggerWandHaptic(activeWandController, kWandHoverHapticDuration);
	lastWandHoveredID = hoveredID;
	lastWandHoveredController = activeWandController;
}

void VR::ResetWandPointingRuntimeState()
{
	ReleaseOCUPointerState();
	InvalidatePresentedMenuSurfaces();
	wandState = {};
	wandHandStates = {};
	activeWandController = ControllerDevice::Both;
	capturedWandController = ControllerDevice::Both;
	lastWandHoveredID = 0;
	lastWandHoveredController = ControllerDevice::Both;
	ResetWandPoseTracking();
	g_controllerRenderModelNames = {};
	g_controllerAimTransforms = {};
}

void VR::RefreshOCUPointerState()
{
	const bool enabled = CanUseWandPointing() && !settings.VRMenuControllerDiagnosticsTestMode &&
	                     globals::menu && globals::menu->IsMenuSessionOpen() && ShouldPresentOverlayInHeadset() &&
	                     GetEffectiveMenuAttachMode() != Settings::OverlayAttachMode::None;
	auto* compositor = enabled ? RE::BSOpenVR::GetIVRCompositor() : nullptr;
	const auto trackingOrigin = compositor ? static_cast<std::uint32_t>(compositor->GetTrackingSpace()) : 0u;
	g_ocuPointerFrame = g_ocuPointerClient.ReadForFrame(static_cast<std::uint64_t>(ImGui::GetFrameCount() + 1),
		trackingOrigin, settings.WandAimPitchTrimDegrees, enabled && compositor);
	ocuPointerAvailable = g_ocuPointerFrame.providerAvailable;
	ocuPointerValid = g_ocuPointerFrame.valid;
	ocuPointerGeneration = g_ocuPointerClient.GetGeneration();
	ocuPointerFrameId = ocuPointerValid ? g_ocuPointerFrame.snapshot.frameId : 0;
	ocuPointerOwnedHands = g_ocuPointerClient.GetOwnedHands();
	if (ocuPointerValid) {
		const auto session = g_ocuPointerFrame.snapshot.sessionId;
		if (g_ocuPointerSession != 0 && g_ocuPointerSession != session) {
			InvalidatePresentedMenuSurfaces();
			ResetWandPoseTracking();
			g_ocuNeedsPresentedSurface = true;
		}
		g_ocuPointerSession = session;
	}
}

bool VR::ShouldShowWandBeam(ControllerDevice a_controller) const
{
	if (!CanUseWandPointing() || settings.VRMenuControllerDiagnosticsTestMode || !globals::menu || !globals::menu->IsMenuSessionOpen() ||
		!ShouldPresentOverlayInHeadset() || GetEffectiveMenuAttachMode() == Settings::OverlayAttachMode::None || !IsIndividualController(a_controller))
		return false;
	const auto& hand = wandHandStates[GetControllerSlot(a_controller)];
	return (!ocuPointerAvailable || hand.ocuOwnsInput) &&
	       WandInteractionPolicy::ShouldShowBeam(ToPolicyHand(a_controller), ToPolicyHand(activeWandController), hand.poseValid, settings.ShowBothWandLasers);
}

bool VR::ShouldSuppressNativeMenuPointer(const RE::BSGeometry* a_geometry) const
{
	if (!globals::game::isVR || !a_geometry || !IsMenuPointerInHeadset() || !ShouldShowWandBeam(activeWandController))
		return false;
	auto* player = RE::PlayerCharacter::GetSingleton();
	auto* nodes = player ? player->GetVRNodeData() : nullptr;
	if (!nodes || nodes->UIPointerGeo.get() != a_geometry)
		return false;
	const auto type = wandState.isIntersecting                                   ? wandState.overlayType :
	                  GetEffectiveMenuAttachMode() == AttachMode::ControllerOnly ? OverlayType::Controller :
	                                                                               OverlayType::HMD;
	if (!ShouldPresentOverlayInHeadset() || !HasRecentMenuPresentation(type))
		return false;
	return type == OverlayType::Controller ? bool(menuControllerTexture) : bool(menuTexture);
}

void VR::UpdateOCUPointerOwnership()
{
	if (!ocuPointerAvailable)
		return;
	std::uint32_t handMask = 0;
	std::uint32_t hitMask = 0;
	float distances[2]{};
	for (const auto controller : { ControllerDevice::Primary, ControllerDevice::Secondary }) {
		const auto& hand = wandHandStates[GetControllerSlot(controller)];
		const auto physicalHand = GetPhysicalHand(*this, controller);
		// Retain released tracked hands so the first click can transfer focus.
		if (hand.poseValid)
			handMask |= 1u << physicalHand;
		// Visibility must survive intermediate input updates and missed surfaces.
		if (WandInteractionPolicy::ShouldShowBeam(ToPolicyHand(controller), ToPolicyHand(activeWandController), hand.poseValid, settings.ShowBothWandLasers)) {
			hitMask |= 1u << physicalHand;
			distances[physicalHand] = hand.isIntersecting ? hand.hitDistance : -GetEffectiveHMDMenuOffset().z;
		}
	}
	g_ocuPointerClient.UpdateOwnership(handMask, hitMask, distances);
	g_ocuPointerFrame = g_ocuPointerClient.GetFrame();
	ocuPointerValid = g_ocuPointerFrame.valid;
	ocuPointerOwnedHands = g_ocuPointerClient.GetOwnedHands();
	ocuPointerGeneration = g_ocuPointerClient.GetGeneration();
	for (const auto controller : { ControllerDevice::Primary, ControllerDevice::Secondary }) {
		auto& hand = wandHandStates[GetControllerSlot(controller)];
		const auto physicalHand = GetPhysicalHand(*this, controller);
		hand.ocuOwnsInput = (ocuPointerOwnedHands & (1u << physicalHand)) != 0;
		hand.ocuTriggerDown = g_ocuPointerClient.TriggerDown(physicalHand);
		hand.ocuTriggerEligible = g_ocuPointerClient.TriggerEligible(physicalHand);
		hand.ocuTriggerSequence = g_ocuPointerClient.TriggerSequence(physicalHand);
		hand.ocuOwnershipGeneration = g_ocuPointerClient.GetHandGeneration(physicalHand);
		if (!hand.ocuOwnsInput) {
			hand.isIntersecting = false;
			hand.hasScreenPosition = false;
		}
	}
}

void VR::ReleaseOCUPointerState()
{
	g_ocuPointerClient.Release();
	g_ocuPointerFrame = {};
	ocuPointerAvailable = false;
	ocuPointerValid = false;
	ocuPointerGeneration = g_ocuPointerClient.GetGeneration();
	ocuPointerFrameId = 0;
	ocuPointerOwnedHands = 0;
	wandState = {};
	wandHandStates = {};
	g_ocuPointerSession = 0;
	g_ocuNeedsPresentedSurface = false;
}

ImVec4 VR::GetWandPointerColor(ControllerDevice a_controller) const
{
	return ResolveWandPointerColor(*this, false, a_controller);
}

ImVec4 VR::GetWandPointerDotColor() const
{
	return ResolveWandPointerColor(*this, true, activeWandController);
}
