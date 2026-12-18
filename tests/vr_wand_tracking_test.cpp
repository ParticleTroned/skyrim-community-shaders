#define NOMINMAX
#include "Features/VR/MenuTracking.h"
#include "Features/VR/OpenVRDetection.h"
#include "Features/VR/WandBeamGeometry.h"
#include "Features/VR/WandPointerFilter.h"
#include "Features/VR/WandSurfaceGeometry.h"
#include <SimpleMath.h>
#include <cmath>
#include <imgui.h>
#include <iostream>
#include <latch>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

using namespace DirectX::SimpleMath;
using namespace DirectX;
enum class ControllerDevice
{
	Primary,
	Secondary,
	Both
};
struct VR
{
	enum class OverlayType
	{
		HMD,
		Controller
	};
	struct PresentedMenuSurface
	{
		Vector3 topLeft{}, topRight{}, bottomLeft{};
		bool valid = false;
	};
	struct Hand
	{
		Vector3 rayOrigin{}, rayDirection{}, beamEndpoint{};
		bool poseValid = false, usingOCUPointer = false, usingAimComponent = false;
		bool moved = false, isIntersecting = false, usingPresentedSurface = false, hasScreenPosition = false;
		vr::TrackedDeviceIndex_t controllerIndex = vr::k_unTrackedDeviceIndexInvalid;
		OverlayType overlayType = OverlayType::HMD;
		ImVec2 uvCoordinates{}, screenPosition{};
		float hitDistance = 0;
	};
	std::array<Hand, 2> wandHandStates{};
	bool ocuPointerAvailable = false, lastKnownLeftHandedMode = false;
	struct
	{
		float WandAimPitchTrimDegrees = 0;
	} settings;
	struct
	{
		VRDetection::RuntimeType runtimeType = VRDetection::RuntimeType::SteamVR;
	} openVRInfo;
	Vector3 GetEffectiveHMDMenuOffset() const { return { 0, 0, -2.4f }; }
	bool inScene = true, nativeSurfaceAvailable = true, customVRCursorVisible = false;
	ControllerDevice activeWandController = ControllerDevice::Primary;
	OverlayType customVRCursorOverlayType = OverlayType::HMD;
	ImVec2 customVRCursorPos{};
	PresentedMenuSurface presentedSurface;
	bool ShouldShowWandBeam(ControllerDevice hand) const { return wandHandStates[hand == ControllerDevice::Primary ? 0 : 1].poseValid; }
	bool IsMenuPointerInHeadset() const { return true; }
	bool ShouldUseInSceneOverlay() const { return inScene; }
	bool GetMenuCanvasSize(std::uint32_t& width, std::uint32_t& height) const
	{
		width = 2000;
		height = 1000;
		return true;
	}
	bool TryGetPresentedMenuSurface(OverlayType, PresentedMenuSurface& output) const
	{
		output = presentedSurface;
		return nativeSurfaceAvailable;
	}
};
namespace globals::features
{
	VR vr;
}
std::size_t GetControllerSlot(ControllerDevice hand) { return hand == ControllerDevice::Secondary ? 1u : 0u; }
using WandPoses = std::array<vr::TrackedDevicePose_t, vr::k_unMaxTrackedDeviceCount>;
enum class WandPoseUpdateMode
{
	None,
	KeepAlive,
	Active
};
WandPoseUpdateMode GetWandPoseUpdateMode(ControllerDevice, bool, vr::TrackedDeviceIndex_t, const Vector3&, const Vector3&)
{
	return WandPoseUpdateMode::Active;
}
Vector3 rawDirection{ 0, 0, -1 };
bool trackingValid = true, controllerStateValid = true, componentAvailable = true;
unsigned componentQueries = 0;
bool hardwareComponentAvailable = true;
vr::ETrackedControllerRole runtimeRole = vr::TrackedControllerRole_RightHand;
Matrix tipTransform = Matrix::CreateRotationX(0.35f);
namespace Util
{
	vr::TrackedDeviceIndex_t GetControllerIndexForDevice(ControllerDevice hand, bool) { return hand == ControllerDevice::Secondary ? 2 : 1; }
	bool TryGetRuntimeControllerState(vr::TrackedDeviceIndex_t, vr::VRControllerState_t&) { return controllerStateValid; }
	Matrix HmdMatrix34ToMatrix(const vr::HmdMatrix34_t& input)
	{
		return { input.m[0][0], input.m[1][0], input.m[2][0], 0,
			input.m[0][1], input.m[1][1], input.m[2][1], 0,
			input.m[0][2], input.m[1][2], input.m[2][2], 0,
			input.m[0][3], input.m[1][3], input.m[2][3], 1 };
	}
}
struct RuntimeSystem
{
	vr::ETrackedControllerRole GetControllerRoleForTrackedDeviceIndex(vr::TrackedDeviceIndex_t) { return runtimeRole; }
} runtimeSystem;
struct RenderModels
{
	bool GetComponentState(const char* model, const char*, vr::VRControllerState_t*, vr::RenderModel_ControllerMode_State_t*, vr::RenderModel_ComponentState_t* output)
	{
		++componentQueries;
		if (!componentAvailable || (!hardwareComponentAvailable && std::string_view(model) == "physical-controller"))
			return false;
		for (unsigned row = 0; row < 3; ++row)
			for (unsigned col = 0; col < 4; ++col)
				output->mTrackingToComponentLocal.m[row][col] = tipTransform.m[col][row];
		return true;
	}
} runtimeRenderModels;
namespace RE
{
	struct BSOpenVR
	{
		static RenderModels* GetIVRRenderModels() { return &runtimeRenderModels; }
		static RuntimeSystem* GetIVRSystem() { return &runtimeSystem; }
	};
}
bool TryGetControllerRenderModelName(vr::TrackedDeviceIndex_t, std::string& name)
{
	name = "physical-controller";
	return true;
}
#include "vr_wand_tracking_state_under_test.h"

#include "vr_wand_aim_under_test.h"

#include "vr_wand_pose_sampling_under_test.h"

bool TryGetControllerPointingRay(vr::TrackedDeviceIndex_t, float, Vector3& origin, Vector3& direction, bool& aim, const WandPoses*)
{
	origin = Vector3::Zero;
	direction = rawDirection;
	direction.Normalize();
	aim = true;
	return trackingValid;
}
bool TryComputeNearestIntersection(const VR&, const Vector3& origin, const Vector3& direction,
	ImVec2& uv, float& distance, VR::OverlayType& type, bool& presented, const WandPoses*)
{
	WandSurfaceGeometry::Hit hit;
	const bool result = WandSurfaceGeometry::TryIntersect({ { -1, .5f, -2.4f }, { 2, 0, 0 }, { 0, -1, 0 } },
		{ origin.x, origin.y, origin.z }, { direction.x, direction.y, direction.z }, hit);
	if (result) {
		uv = { hit.u, hit.v };
		distance = hit.distance;
		type = VR::OverlayType::HMD;
		presented = true;
	}
	return result;
}
#include "vr_wand_tracking_under_test.h"

VR::OverlayType GetWandBeamOverlayType(const VR& vr, ControllerDevice hand) { return vr.wandHandStates[GetControllerSlot(hand)].overlayType; }
namespace WandBeamRenderer
{
	constexpr float RadiusPixels = 2.0f;
}
#include "vr_wand_projection_under_test.h"

void Require(bool condition, const char* message)
{
	if (!condition)
		throw std::runtime_error(message);
}
void TestEdgesAndStalls()
{
	VR vr;
	ImGui::CreateContext();
	ImGui::GetIO().DisplaySize = { 2000, 1000 };
	for (int rate : { 30, 45, 90, 144 }) {
		g_wandRayHistory = {};
		bool sawMiss = false, reacquired = false;
		Vector3 previous;
		for (int frame = 0; frame < rate * 4; ++frame) {
			const float t = float(frame) / rate;
			rawDirection = { 1.0f + .1f * std::sin(t * 3.14159265f), 0, -2.4f };
			const double seconds = t + (frame >= rate * 2 ? .4 : 0);
			VRMenuTracking::Frame sample;
			sample.seconds = seconds;
			SampleWandHand(vr, ControllerDevice::Primary, false, sample);
			UpdateWandScreenPosition(vr, ControllerDevice::Primary);
			const auto& hand = vr.wandHandStates[0];
			Require(hand.poseValid && std::abs(hand.rayDirection.Length() - 1) < 1e-5f, "filtered ray lost normalization");
			if (frame)
				Require((hand.rayDirection - previous).Length() < .02f, "edge crossing or stall snapped the beam direction");
			previous = hand.rayDirection;
			const auto beamDirection = hand.beamEndpoint - hand.rayOrigin;
			Require(beamDirection.Cross(hand.rayDirection).Length() < 1e-5f, "beam diverged from the filtered input ray");
			if (!hand.isIntersecting) {
				sawMiss = true;
				Require(!hand.hasScreenPosition, "off-surface ray retained an actionable cursor");
			} else {
				reacquired |= sawMiss;
				Require(std::abs(hand.beamEndpoint.x - (hand.uvCoordinates.x * 2 - 1)) < 1e-5f,
					"cursor and beam disagree on the selected point");
			}
		}
		Require(sawMiss && reacquired, "edge scenario did not exercise misses and reacquisition");
	}
	trackingValid = false;
	VRMenuTracking::Frame sample;
	sample.seconds = 10;
	SampleWandHand(vr, ControllerDevice::Primary, false, sample);
	Require(!vr.wandHandStates[0].poseValid && !vr.wandHandStates[0].isIntersecting, "lost tracking left an active ray");
	trackingValid = true;
	rawDirection = { 0, 0, -1 };
	sample.seconds = 10.01;
	SampleWandHand(vr, ControllerDevice::Primary, false, sample);
	Require((vr.wandHandStates[0].rayDirection - rawDirection).Length() < 1e-5f,
		"tracking recovery inherited an old direction");
	ImGui::DestroyContext();
}
void TestAimFallback()
{
	Matrix result;
	g_controllerAimTransforms = {};
	Require(TryGetControllerAimTransform(1, result), "initial tip calibration failed");
	const auto expected = result;
	hardwareComponentAvailable = false;
	tipTransform = Matrix::CreateRotationX(.8f);
	const auto queriesBeforeFailure = componentQueries;
	Require(TryGetControllerAimTransform(1, result) && result == expected && componentQueries == queriesBeforeFailure + 1,
		"temporary hardware lookup failure switched to a differently calibrated fallback");
	componentAvailable = false;
	Require(TryGetControllerAimTransform(1, result) && result == expected, "component lookup failure switched to base-pose aim");
	Require(!TryGetControllerAimTransform(2, result), "a different device inherited a cached aim transform");
	controllerStateValid = false;
	Require(TryGetControllerAimTransform(1, result) && result == expected, "input lookup failure discarded calibration");
	controllerStateValid = componentAvailable = hardwareComponentAvailable = true;
	tipTransform = Matrix::CreateRotationX(.4f);
	Require(TryGetControllerAimTransform(1, result) && result != expected, "recovered component failed to update");
	const auto recovered = result;
	tipTransform._41 = std::numeric_limits<float>::quiet_NaN();
	Require(TryGetControllerAimTransform(1, result) && result == recovered, "invalid tip translation poisoned the cached ray");
	componentAvailable = false;
	runtimeRole = vr::TrackedControllerRole_LeftHand;
	Require(!TryGetControllerAimTransform(1, result), "changed controller role inherited the prior hand calibration");
	runtimeRole = vr::TrackedControllerRole_RightHand;
	componentAvailable = true;
	tipTransform = Matrix::Identity;
}
struct TrackingCompositor
{
	unsigned poseReads = 0, originReads = 0;
	bool fail = false;
	vr::EVRCompositorError GetLastPoses(vr::TrackedDevicePose_t* poses, uint32_t, vr::TrackedDevicePose_t*, uint32_t)
	{
		++poseReads;
		poses[0].bPoseIsValid = true;
		return fail ? vr::VRCompositorError_RequestFailed : vr::VRCompositorError_None;
	}
	vr::ETrackingUniverseOrigin GetTrackingSpace()
	{
		++originReads;
		return vr::TrackingUniverseStanding;
	}
};
void TestPosePublication()
{
	VRMenuTracking::Store store;
	TrackingCompositor compositor;
	VRMenuTracking::Frame first, second;
	Require(!store.Read(first), "uninitialized tracking appeared valid");
	WandPoses poses{};
	poses[0].bPoseIsValid = poses[1].bPoseIsValid = true;
	poses[0].mDeviceToAbsoluteTracking.m[0][3] = 3;
	poses[1].mDeviceToAbsoluteTracking.m[0][3] = 6;
	store.SetActive(true);
	store.CaptureRequested(compositor, poses.data(), static_cast<uint32_t>(poses.size()), 1, true, [] { return 1.25; });
	Require(store.Read(first) && store.Read(second) && first.cycle == second.cycle && first.seconds == second.seconds,
		"input and rendering received different samples within one compositor cycle");
	Require(first.poses[0].mDeviceToAbsoluteTracking.m[0][3] == 3 && first.poses[1].mDeviceToAbsoluteTracking.m[0][3] == 6,
		"head and controller poses were not published together");
	store.CaptureRequested(compositor, nullptr, 0, 2, false, [] { return 1.3; });
	Require(!store.Read(second) && second.cycle == 2 && !second.poses[1].bPoseIsValid, "failed wait reused stale tracking");
	Require(first.cycle == 1 && first.poses[1].bPoseIsValid, "new publication mutated a consumer's snapshot");
	Matrix aim;
	Require(TryGetControllerAimTransform(1, aim), "disconnect test could not initialize the tip");
	VRMenuTracking::poses.SetActive(true);
	VRMenuTracking::poses.CaptureRequested(compositor, poses.data(), static_cast<uint32_t>(poses.size()), 3, true, [] { return 1.4; });
	VRMenuTracking::Frame sampled;
	Require(TryGetWandPoses(sampled) && !g_controllerAimTransforms[1].transform,
		"disconnected controller retained calibration after its index left the active hand roles");
	VRMenuTracking::poses.SetActive(false);
}
void TestBeamProjection()
{
	VR vr;
	auto& hand = vr.wandHandStates[0];
	hand.poseValid = hand.isIntersecting = hand.hasScreenPosition = true;
	hand.screenPosition = { 1000, 500 };
	hand.rayOrigin = { -.6f, 0, .5f };
	hand.beamEndpoint = { 0, 0, .5f };
	WandBeamGeometry::ScreenBeam beam;
	const auto project = [&](const Matrix& world) {
		return TryProjectWandBeam(vr, ControllerDevice::Primary, VR::OverlayType::HMD, world,
			Matrix::Identity, { 0, 0, 1000, 1000 }, 1000, 1000, beam);
	};
	Require(project(Matrix::CreateTranslation(.4f, 0, .5f)) && std::abs(beam.endpoints[2] - 700) < .001f,
		"beam did not follow the current in-scene menu surface");
	Require(project(Matrix::CreateTranslation(-.2f, 0, .5f)) && std::abs(beam.endpoints[2] - 400) < .001f,
		"moving the menu retained a stale hit endpoint");
	vr.inScene = false;
	vr.presentedSurface = { { -.2f, .5f, .5f }, { .8f, .5f, .5f }, { -.2f, -.5f, .5f }, true };
	Require(project(Matrix::Identity) && std::abs(beam.endpoints[2] - 650) < .001f,
		"native overlay beam missed the current surface");
	vr.nativeSurfaceAvailable = false;
	Require(!project(Matrix::Identity), "missing SteamVR geometry projected an invented hit");
	hand.isIntersecting = false;
	hand.beamEndpoint.x = .1f;
	Require(project(Matrix::Identity) && std::abs(beam.endpoints[2] - 550) < .001f,
		"off-menu beam replaced the continuous filtered endpoint");
}

void TestIdlePoseCapture()
{
	TrackingCompositor compositor;
	VRMenuTracking::Store store;
	VRMenuTracking::Frame sample;
	unsigned clockReads = 0;
	const auto capture = [&](uint64_t cycle, const vr::TrackedDevicePose_t* poses = nullptr, uint32_t count = 0, bool success = true) {
		store.CaptureRequested(compositor, poses, count, cycle, success, [&] { ++clockReads; return double(cycle); });
	};
	for (uint64_t cycle = 1; cycle <= 5000; ++cycle) {
		Require(!store.Read(sample), "Inactive consumers must not activate capture");
		capture(cycle);
	}
	Require(!compositor.poseReads && !compositor.originReads && !clockReads,
		"Idle menus must not read compositor poses, tracking origin or clocks");
	store.SetActive(true);
	Require(!store.Read(sample), "Opening a menu must wait for a fresh compositor cycle");
	capture(5001);
	Require(store.Read(sample) && sample.cycle == 5001 && compositor.poseReads == 1,
		"A menu request must acquire missing native poses on the next cycle");
	WandPoses complete{};
	complete[0].bPoseIsValid = true;
	capture(5002, complete.data(), static_cast<uint32_t>(complete.size()));
	Require(compositor.poseReads == 1 && store.Read(sample) && sample.cycle == 5002,
		"Complete native poses must avoid an additional compositor call");
	capture(5003);
	store.SetActive(true);
	Require(store.Read(sample) && sample.cycle == 5003, "Repeated demand must preserve the current session");
	capture(5004);
	capture(5005);
	Require(store.Read(sample) && sample.cycle == 5005,
		"An active menu must retain fresh tracking when compositor cycles outpace consumers");
	const auto reads = clockReads;
	const auto idlePoseReads = compositor.poseReads;
	store.SetActive(false);
	Require(!store.Read(sample), "Closing must invalidate the current snapshot immediately");
	for (uint64_t cycle = 5006; cycle <= 10000; ++cycle)
		capture(cycle);
	Require(clockReads == reads && compositor.originReads == reads && compositor.poseReads == idlePoseReads,
		"Closing the last consumer must stop capture immediately");
	store.SetActive(true);
	Require(!store.Read(sample) && !sample.valid, "Reopening must not reuse the previous menu's poses");
	compositor.fail = true;
	capture(10001);
	Require(!store.Read(sample) && sample.cycle == 10001 && !sample.valid,
		"A failed compositor read must invalidate the new snapshot");
	compositor.fail = false;
	capture(10002);
	Require(store.Read(sample) && sample.cycle == 10002, "Tracking must recover on the next requested cycle");
	const auto poseReads = compositor.poseReads;
	capture(10003, nullptr, 0, false);
	Require(!store.Read(sample) && compositor.poseReads == poseReads,
		"A failed native wait must not fetch potentially stale poses");
}
void TestSessionRace()
{
	VRMenuTracking::Store store;
	TrackingCompositor compositor;
	VRMenuTracking::Frame sample;
	std::latch sampling(1), resume(1);
	store.SetActive(true);
	std::jthread producer([&] {
		store.CaptureRequested(compositor, nullptr, 0, 1, true, [&] {
			sampling.count_down();
			resume.wait();
			return 1.0;
		});
	});
	sampling.wait();
	store.SetActive(false);
	store.SetActive(true);
	resume.count_down();
	producer.join();
	Require(!store.Read(sample), "A prior session's in-flight sample must not reach a reopened menu");
	store.CaptureRequested(compositor, nullptr, 0, 2, true, [] { return 2.0; });
	Require(store.Read(sample) && sample.cycle == 2, "Reopened tracking must recover on a fresh cycle");
}
int main()
{
	try {
		TestEdgesAndStalls();
		TestAimFallback();
		TestPosePublication();
		TestIdlePoseCapture();
		TestSessionRace();
		TestBeamProjection();
		std::cout << "Continuous rays, edge safety, 30/45/90/144 Hz stalls, aim fallback and compositor snapshots passed\n";
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
