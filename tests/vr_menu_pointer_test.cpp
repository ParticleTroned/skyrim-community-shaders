#include "Api/AcceptedDrawGeometryScope.h"
#include <d3d11.h>

#include <array>
#include <iostream>
#include <stdexcept>

namespace
{
	CSX::Api::AcceptedDrawGeometryScope geometryScope;
	unsigned suppressionDepth = 0;
	bool dispatching = false;
	void Require(bool a_condition, const char* a_message)
	{
		if (!a_condition)
			throw std::runtime_error(a_message);
	}
	struct AcceptedDrawRegistry
	{
		static bool IsDispatching() { return dispatching; }
	};
}
namespace CSX::Api
{
#include "accepted_draw_geometry_match_under_test.h"

}

namespace RE
{
	struct Geometry
	{
		Geometry* parent = nullptr;
		bool culled = false;
		bool GetAppCulled() const { return culled; }
	};
	using NiAVObject = Geometry;
	using BSGeometry = Geometry;
	struct PlayerCharacter
	{
		struct Nodes
		{
			struct
			{
				Geometry* value = nullptr;
				Geometry* get() const { return value; }
			} UIPointerGeo, PlayerWorldNode;
		} nodes;
		bool hasNodes = true;
		static inline PlayerCharacter* player = nullptr;
		static inline unsigned lookups = 0;
		static PlayerCharacter* GetSingleton()
		{
			++lookups;
			return player;
		}
		Nodes* GetVRNodeData() { return hasNodes ? &nodes : nullptr; }
	};
}

struct VR
{
	enum class OverlayType
	{
		HMD,
		Controller
	};
	OverlayType customVRCursorOverlayType = OverlayType::HMD;
	bool customVRCursorVisible = false;
	struct
	{
		bool isIntersecting = true;
		OverlayType overlayType = OverlayType::HMD;
	} wandState;
	enum class AttachMode
	{
		HMDOnly,
		ControllerOnly
	};
	AttachMode GetEffectiveMenuAttachMode() const { return customVRCursorOverlayType == OverlayType::Controller ? AttachMode::ControllerOnly : AttachMode::HMDOnly; }
	bool headsetPointer = false, presenting = true, showBeam = true;
	bool recentlyPresented = true;
	mutable unsigned presentationQueries = 0;
	bool HasRecentMenuPresentation(OverlayType) const
	{
		++presentationQueries;
		return recentlyPresented;
	}
	const void* menuTexture = this;
	const void* menuControllerTexture = nullptr;
	int activeWandController = 0;
	bool IsMenuPointerInHeadset() const { return headsetPointer; }
	bool ShouldPresentOverlayInHeadset() const { return presenting; }
	bool ShouldShowWandBeam(int) const { return showBeam; }
	bool ShouldSuppressNativeMenuPointer(const RE::BSGeometry*) const;
};

using AttachMode = VR::AttachMode;

struct Upscaling
{
	bool latched = true;
	bool vrMenuParallelBridgeDrawInProgress = false;
	unsigned vrMenuDrawInterfaceDepth = 1;
	bool captureSucceeds = true;
	unsigned captures = 0;
	bool instanced = false;
	std::array<int64_t, 5> arguments{};
	mutable unsigned latchQueries = 0;
	bool IsVRRenderScaleModeLatched() const
	{
		++latchQueries;
		return latched;
	}
	const void* vrMenuPointerGeometry = nullptr;
	uint32_t vrMenuPointerPresentationFrame = UINT_MAX;
	bool vrMenuPointerPresentationVisible = false;
	ID3D11ShaderResourceView* GetCurrentVRMenuPointerOverlay(uint32_t);
	struct
	{
		ID3D11ShaderResourceView* layer = nullptr;
		uint32_t capturedFrame = 0, capturedGeneration = 0;
		void Invalidate(uint32_t, uint32_t) { layer = nullptr; }
		ID3D11ShaderResourceView* GetLayer(uint32_t frame, uint32_t generation) const
		{
			return frame == capturedFrame && generation == capturedGeneration ? layer : nullptr;
		}
	} vrMenuPointerOverlay;
	uint32_t contractGeneration = 1;
	uint32_t GetActiveVRRenderScaleContractGeneration() const { return contractGeneration; }
	bool CaptureVRMenuPointerOverlay(ID3D11DeviceContext*, UINT a_indices, UINT a_instances,
		UINT a_start, INT a_base, UINT a_firstInstance, bool a_instanced)
	{
		++captures;
		arguments = { a_indices, a_instances, a_start, a_base, a_firstInstance };
		instanced = a_instanced;
		return captureSucceeds;
	}
	static bool TryCaptureVRMenuPointerDraw(ID3D11DeviceContext*, UINT, UINT, UINT, INT, UINT, bool);
};
namespace globals
{
	struct State
	{
		uint32_t frameCount = 1;
	} stateValue;
	State* state = &stateValue;
	namespace game
	{
		bool isVR = true;
	}
	namespace d3d
	{
		ID3D11DeviceContext* context = nullptr;
	}
	namespace features
	{
		Upscaling upscaling;
		VR vr;
	}
}
bool explicitMenu = true;
unsigned menuQueries = 0;
bool IsExplicitVRMenuPresentationContextActive()
{
	++menuQueries;
	return explicitMenu;
}
bool IsVRMenuPointerBranchValid(const RE::NiAVObject*, const RE::NiAVObject*, bool);
#include "vr_menu_pointer_presentation_under_test.h"
#include "vr_menu_pointer_under_test.h"
#include "vr_menu_pointer_visibility_under_test.h"
#include "vr_native_pointer_suppression_under_test.h"

void TestPointerAdmission()
{
	int contextIdentity, otherContextIdentity, pass, nestedPass;
	RE::Geometry pointer, otherGeometry, pointerNode, playerWorld, hiddenWorld;
	pointer.parent = &pointerNode;
	pointerNode.parent = &playerWorld;
	playerWorld.parent = &hiddenWorld;
	hiddenWorld.culled = true;
	auto* context = reinterpret_cast<ID3D11DeviceContext*>(&contextIdentity);
	auto* otherContext = reinterpret_cast<ID3D11DeviceContext*>(&otherContextIdentity);
	globals::d3d::context = context;
	RE::PlayerCharacter player;
	RE::PlayerCharacter::player = &player;
	player.nodes.UIPointerGeo.value = &pointer;
	player.nodes.PlayerWorldNode.value = &playerWorld;
	auto& upscaling = globals::features::upscaling;
	auto draw = [&](bool instanced = true, ID3D11DeviceContext* ctx = nullptr) {
		return Upscaling::TryCaptureVRMenuPointerDraw(ctx ? ctx : context, 6, 2, 3, -7, 1, instanced);
	};
	auto rejects = [&] {
		const auto captures = upscaling.captures;
		Require(!draw() && captures == upscaling.captures, "unrelated or inactive draw was captured");
	};
	rejects();
	geometryScope.Begin(&pass);
	rejects();
	geometryScope.Activate(&pass, &otherGeometry);
	const auto queries = menuQueries;
	const auto latchQueries = upscaling.latchQueries;
	rejects();
	Require(menuQueries == queries, "unrelated geometry queried menu state");
	Require(upscaling.latchQueries == latchQueries, "unrelated geometry queried render-scale state");
	geometryScope.Activate(&pass, &pointer);
	Require(draw(), "hidden world ancestor suppressed the native map pointer");
	Require(upscaling.instanced && upscaling.arguments == std::array<int64_t, 5>{ 6, 2, 3, -7, 1 },
		"stereo draw arguments changed");
	Require(draw(false) && !upscaling.instanced, "indexed draw family changed");
	upscaling.captureSucceeds = false;
	Require(!draw(), "failed replay suppressed the native laser");
	upscaling.captureSucceeds = true;
	geometryScope.Begin(&nestedPass);
	rejects();
	geometryScope.Activate(&nestedPass, &otherGeometry);
	rejects();
	geometryScope.End(&nestedPass);
	Require(draw(), "nested draw lost the parent pointer identity");
	geometryScope.Suspend();
	rejects();
	geometryScope.Activate(&pass, &pointer);
	suppressionDepth = 1;
	rejects();
	suppressionDepth = 0;
	dispatching = true;
	rejects();
	dispatching = false;
	player.nodes.UIPointerGeo.value = nullptr;
	rejects();
	player.nodes.UIPointerGeo.value = &pointer;
	player.hasNodes = false;
	rejects();
	player.hasNodes = true;
	RE::PlayerCharacter::player = nullptr;
	rejects();
	RE::PlayerCharacter::player = &player;
	const auto lookups = RE::PlayerCharacter::lookups;
	globals::game::isVR = false;
	rejects();
	globals::game::isVR = true;
	upscaling.vrMenuParallelBridgeDrawInProgress = true;
	rejects();
	upscaling.vrMenuParallelBridgeDrawInProgress = false;
	Require(RE::PlayerCharacter::lookups == lookups, "inactive paths inspected player geometry");
	upscaling.latched = false;
	rejects();
	upscaling.latched = true;
	upscaling.vrMenuDrawInterfaceDepth = 0;
	Require(draw(), "native scene pointer outside DrawInterface was not captured");
	explicitMenu = false;
	rejects();
	explicitMenu = true;
	int layerIdentity;
	auto rejectsVisibility = [&] {
		upscaling.vrMenuPointerOverlay.layer = reinterpret_cast<ID3D11ShaderResourceView*>(&layerIdentity);
		rejects();
		Require(!upscaling.vrMenuPointerOverlay.layer, "rejected pointer visibility retained a captured layer");
	};
	pointer.culled = true;
	rejectsVisibility();
	pointer.culled = false;
	playerWorld.culled = true;
	rejectsVisibility();
	playerWorld.culled = false;
	player.nodes.PlayerWorldNode.value = nullptr;
	rejectsVisibility();
	player.nodes.PlayerWorldNode.value = &otherGeometry;
	rejectsVisibility();
	player.nodes.PlayerWorldNode.value = &playerWorld;
	pointerNode.parent = &otherGeometry;
	rejectsVisibility();
	pointerNode.parent = &playerWorld;
	++globals::state->frameCount;
	Require(draw(), "restored pointer branch was not admitted on the next frame");
	upscaling.vrMenuDrawInterfaceDepth = 1;
	Require(!draw(true, otherContext), "auxiliary context was admitted");
	Require(!Upscaling::TryCaptureVRMenuPointerDraw(nullptr, 6, 2, 0, 0, 0, true), "null context was admitted");
	Require(!Upscaling::TryCaptureVRMenuPointerDraw(context, 0, 2, 0, 0, 0, true), "empty index draw was admitted");
	Require(!Upscaling::TryCaptureVRMenuPointerDraw(context, 6, 0, 0, 0, 0, true), "empty instance draw was admitted");
	globals::state = nullptr;
	rejects();
	globals::state = &globals::stateValue;
	geometryScope.End(&pass);
	rejects();
	RE::PlayerCharacter::player = nullptr;
}

void TestPointerVisibility()
{
	RE::Geometry pointer, parent, playerWorld, hiddenWorld, unrelated;
	pointer.parent = &parent;
	parent.parent = &playerWorld;
	playerWorld.parent = &hiddenWorld;
	Require(IsVRMenuPointerBranchValid(&pointer, &playerWorld, true), "visible pointer rejected");
	hiddenWorld.culled = true;
	Require(IsVRMenuPointerBranchValid(&pointer, &playerWorld, true), "hidden world ancestor suppressed the map pointer");
	pointer.culled = true;
	Require(!IsVRMenuPointerBranchValid(&pointer, &playerWorld, true), "hidden pointer was eligible for capture");
	pointer.culled = false;
	parent.culled = true;
	Require(!IsVRMenuPointerBranchValid(&pointer, &playerWorld, true), "hidden pointer parent was eligible for capture");
	parent.culled = false;
	playerWorld.culled = true;
	Require(!IsVRMenuPointerBranchValid(&pointer, &playerWorld, true), "hidden player root was eligible for capture");
	playerWorld.culled = false;
	Require(!IsVRMenuPointerBranchValid(&pointer, &unrelated, true), "unrelated root admitted the pointer");
	Require(!IsVRMenuPointerBranchValid(&pointer, nullptr, true), "missing player root admitted the pointer");
	parent.parent = nullptr;
	Require(!IsVRMenuPointerBranchValid(&pointer, &playerWorld, true), "detached pointer was visible");
	parent.parent = &pointer;
	Require(!IsVRMenuPointerBranchValid(&pointer, &playerWorld, true), "cyclic ancestry was not bounded");
	Require(!IsVRMenuPointerBranchValid(&pointer, &playerWorld, false), "presentation ancestry cycle was not bounded");
	Require(!IsVRMenuPointerBranchValid(nullptr, &playerWorld, true), "missing pointer was visible");
	std::array<RE::Geometry, 129> ancestry;
	for (size_t index = 1; index < ancestry.size(); ++index)
		ancestry[index - 1].parent = &ancestry[index];
	Require(IsVRMenuPointerBranchValid(&ancestry.front(), &ancestry[127], true), "root at the traversal limit was rejected");
	Require(!IsVRMenuPointerBranchValid(&ancestry.front(), &ancestry.back(), true), "ancestry exceeded the traversal limit");
	Require(!IsVRMenuPointerBranchValid(&ancestry.front(), &ancestry.back(), false), "presentation ancestry exceeded the traversal limit");
}

void TestPointerStereoPresentation()
{
	RE::Geometry pointer, replacement, parent, playerWorld, hiddenWorld;
	pointer.parent = &parent;
	parent.parent = &playerWorld;
	playerWorld.parent = &hiddenWorld;
	hiddenWorld.culled = true;
	RE::PlayerCharacter player;
	player.nodes.UIPointerGeo.value = &pointer;
	player.nodes.PlayerWorldNode.value = &playerWorld;
	RE::PlayerCharacter::player = &player;
	auto& upscaling = globals::features::upscaling;
	upscaling = {};
	int layerIdentity, pass, contextIdentity;
	auto* layer = reinterpret_cast<ID3D11ShaderResourceView*>(&layerIdentity);
	globals::d3d::context = reinterpret_cast<ID3D11DeviceContext*>(&contextIdentity);
	geometryScope.Begin(&pass);
	geometryScope.Activate(&pass, &pointer);
	auto capture = [&](uint32_t frame) {
		globals::state->frameCount = frame;
		Require(Upscaling::TryCaptureVRMenuPointerDraw(globals::d3d::context, 12, 2, 0, 0, 0, true), "visible native draw was not captured");
		upscaling.vrMenuPointerOverlay.layer = layer;
		upscaling.vrMenuPointerOverlay.capturedFrame = frame;
		upscaling.vrMenuPointerOverlay.capturedGeneration = upscaling.contractGeneration;
	};
	capture(10);
	parent.culled = true;
	Require(upscaling.GetCurrentVRMenuPointerOverlay(10) == layer, "post-draw pointer hiding discarded the current capture");
	player.nodes.UIPointerGeo.value = &replacement;
	player.nodes.PlayerWorldNode.value = nullptr;
	Require(upscaling.GetCurrentVRMenuPointerOverlay(10) == layer, "pointer ownership changed the frozen second-eye image");
	player.nodes.UIPointerGeo.value = &pointer;
	player.nodes.PlayerWorldNode.value = &playerWorld;
	Require(upscaling.GetCurrentVRMenuPointerOverlay(11) == nullptr, "previous-frame pointer survived without a new capture");
	parent.culled = false;
	Require(upscaling.GetCurrentVRMenuPointerOverlay(11) == nullptr, "late visibility change affected only second eye");
	capture(12);
	Require(upscaling.GetCurrentVRMenuPointerOverlay(12) == layer, "new visible frame did not recover");
	capture(13);
	player.nodes.UIPointerGeo.value = &replacement;
	Require(upscaling.GetCurrentVRMenuPointerOverlay(13) == nullptr, "replacement geometry consumed an old pointer layer");
	player.nodes.UIPointerGeo.value = &pointer;
	capture(14);
	explicitMenu = false;
	Require(upscaling.GetCurrentVRMenuPointerOverlay(14) == nullptr, "closed menu retained pointer");
	explicitMenu = true;
	upscaling.vrMenuPointerOverlay.layer = nullptr;
	Require(upscaling.GetCurrentVRMenuPointerOverlay(15) == nullptr, "missing current-frame layer reused pointer");
	globals::state->frameCount = 15;
	const auto captures = upscaling.captures;
	Require(!Upscaling::TryCaptureVRMenuPointerDraw(globals::d3d::context, 12, 2, 0, 0, 0, true) && upscaling.captures == captures,
		"late capture changed the frozen stereo presentation");
	capture(16);
	globals::features::vr.customVRCursorVisible = true;
	globals::features::vr.headsetPointer = true;
	Require(upscaling.GetCurrentVRMenuPointerOverlay(16) == nullptr, "native overlay duplicated the active CSX pointer");
	globals::features::vr.customVRCursorVisible = false;
	globals::features::vr.headsetPointer = false;
	Require(upscaling.GetCurrentVRMenuPointerOverlay(16) == nullptr, "CSX pointer closure changed only the second eye");
	capture(17);
	Require(upscaling.GetCurrentVRMenuPointerOverlay(17) == layer, "native overlay did not recover after CSX relinquished the target");
	globals::features::vr.customVRCursorVisible = true;
	globals::features::vr.headsetPointer = true;
	Require(upscaling.GetCurrentVRMenuPointerOverlay(17) == layer, "CSX acquisition changed only the second eye");
	capture(18);
	Require(upscaling.GetCurrentVRMenuPointerOverlay(18) == nullptr, "new stereo frame did not suppress the replaced pointer");
	globals::features::vr.customVRCursorVisible = false;
	globals::features::vr.headsetPointer = false;
	capture(19);
	playerWorld.culled = true;
	Require(upscaling.GetCurrentVRMenuPointerOverlay(19) == layer, "post-draw root hiding discarded the current capture");
	playerWorld.culled = false;
	Require(upscaling.GetCurrentVRMenuPointerOverlay(19) == layer, "root visibility changed between eyes");
	Require(upscaling.GetCurrentVRMenuPointerOverlay(20) == nullptr, "stale capture survived root visibility recovery");
	capture(21);
	player.nodes.PlayerWorldNode.value = nullptr;
	Require(upscaling.GetCurrentVRMenuPointerOverlay(21) == nullptr, "missing root retained the pointer layer");
	player.nodes.PlayerWorldNode.value = &playerWorld;
	capture(22);
	player.nodes.PlayerWorldNode.value = &replacement;
	Require(upscaling.GetCurrentVRMenuPointerOverlay(22) == nullptr, "replacement root retained the detached pointer layer");
	player.nodes.PlayerWorldNode.value = &playerWorld;
	Require(upscaling.GetCurrentVRMenuPointerOverlay(22) == nullptr, "root replacement changed visibility between eyes");
	capture(23);
	Require(upscaling.GetCurrentVRMenuPointerOverlay(23) == layer, "restored root did not recover on the next frame");
	capture(24);
	++upscaling.contractGeneration;
	Require(upscaling.GetCurrentVRMenuPointerOverlay(24) == nullptr, "old generation retained the pointer layer");
	capture(25);
	Require(upscaling.GetCurrentVRMenuPointerOverlay(25) == layer, "new-generation capture was not presented");
	capture(26);
	parent.parent = &replacement;
	Require(upscaling.GetCurrentVRMenuPointerOverlay(26) == nullptr, "detached branch retained the pointer layer");
	parent.parent = &playerWorld;
	Require(upscaling.GetCurrentVRMenuPointerOverlay(26) == nullptr, "reparenting changed visibility between eyes");
	capture(27);
	Require(upscaling.GetCurrentVRMenuPointerOverlay(27) == layer, "reattached pointer branch did not recover");
	geometryScope.End(&pass);
	RE::PlayerCharacter::player = nullptr;
}

void TestNativePointerSuppression()
{
	RE::Geometry pointer, unrelated;
	RE::PlayerCharacter player;
	player.nodes.UIPointerGeo.value = &pointer;
	RE::PlayerCharacter::player = &player;
	auto& vr = globals::features::vr;
	vr.customVRCursorVisible = true;
	vr.headsetPointer = true;
	Require(vr.ShouldSuppressNativeMenuPointer(&pointer), "active CSX target left the native beam visible");
	const auto presentationQueries = vr.presentationQueries;
	Require(!vr.ShouldSuppressNativeMenuPointer(&unrelated) && !vr.ShouldSuppressNativeMenuPointer(nullptr), "unrelated geometry was suppressed");
	Require(vr.presentationQueries == presentationQueries, "unrelated geometry queried presentation state");
	vr.recentlyPresented = false;
	Require(!vr.ShouldSuppressNativeMenuPointer(&pointer), "unsubmitted menu texture hid the fallback pointer");
	vr.recentlyPresented = true;
	vr.customVRCursorVisible = vr.wandState.isIntersecting = false;
	Require(vr.ShouldSuppressNativeMenuPointer(&pointer), "leaving the UI resurrected the native pointer beside the CSX beam");
	vr.wandState.isIntersecting = true;
	for (bool* flag : { &vr.headsetPointer, &vr.presenting, &vr.showBeam, &globals::game::isVR }) {
		*flag = false;
		const auto lookups = RE::PlayerCharacter::lookups;
		Require(!vr.ShouldSuppressNativeMenuPointer(&pointer), "inactive CSX replacement hid the native pointer");
		if (flag == &vr.headsetPointer || flag == &vr.showBeam || flag == &globals::game::isVR)
			Require(RE::PlayerCharacter::lookups == lookups, "inactive pointer replacement inspected player geometry");
		*flag = true;
	}
	vr.menuTexture = nullptr;
	Require(!vr.ShouldSuppressNativeMenuPointer(&pointer), "missing CSX texture hid the fallback pointer");
	vr.menuControllerTexture = &vr;
	Require(!vr.ShouldSuppressNativeMenuPointer(&pointer), "an unrelated controller texture replaced a missing HMD target");
	vr.customVRCursorOverlayType = vr.wandState.overlayType = VR::OverlayType::Controller;
	Require(vr.ShouldSuppressNativeMenuPointer(&pointer), "controller-only presentation kept the duplicate native pointer");
	vr.menuTexture = &vr;
	vr.menuControllerTexture = nullptr;
	Require(!vr.ShouldSuppressNativeMenuPointer(&pointer), "an unrelated HMD texture replaced a missing controller target");
	vr.customVRCursorOverlayType = vr.wandState.overlayType = VR::OverlayType::HMD;
	player.hasNodes = false;
	Require(!vr.ShouldSuppressNativeMenuPointer(&pointer), "missing VR nodes were admitted");
	player.hasNodes = true;
	RE::PlayerCharacter::player = nullptr;
	Require(!vr.ShouldSuppressNativeMenuPointer(&pointer), "missing player was admitted");
	vr.customVRCursorVisible = false;
}

int main()
try {
	TestPointerAdmission();
	TestPointerVisibility();
	TestPointerStereoPresentation();
	TestNativePointerSuppression();
	std::cout << "VR menu pointer: identity, scope, outside-interface capture, stereo arguments, freshness and visibility passed\n";
} catch (const std::exception& e) {
	std::cerr << e.what() << '\n';
	return 1;
}
